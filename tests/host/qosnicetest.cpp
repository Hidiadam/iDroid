// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of QoS/policy decoding and Linux nice delta mapping (kernel/qos_nice.h).
#include <climits>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include "../../kernel/qos_nice.h"

namespace qn = idroid::qos_nice;
namespace {
int failures = 0;
void check(bool ok, const char* what) { printf("%s %s\n", ok ? "ok  " : "FAIL", what); failures += !ok; }
constexpr uint32_t make_pp(uint32_t qos, int relpri = 0, uint32_t flags = 0, uint32_t ovr = 0) {
  uint32_t pp = flags;
  if (qos >= 1 && qos < qn::kQosLast)
    pp |= (1u << (qn::kPrioQosClassShift + qos - 1)) |
          (static_cast<uint32_t>(static_cast<uint8_t>(relpri - 1)) & qn::kPrioRelpriMask);
  if (ovr >= 1 && ovr < qn::kQosLast)
    pp |= (1u << (qn::kPrioQosOverrideShift + ovr - 1)) | qn::kPrioOverrideQosFlag;
  return pp;
}
}  // namespace

int main() {
  for (bool app : {false, true}) {
    const auto priority = qn::main_priority(app);
    const auto decoded = qn::decode_pthread_priority(priority);
    const auto state = qn::pack_state(qn::main_class(app), false, false);
    check(priority == (app ? 0x20ffu : 0x08ffu) && decoded.relpri_valid && decoded.relpri == 0 &&
              decoded.qos == qn::main_class(app) && qn::effective_nice_delta(state) == (app ? -4 : 0),
          app ? "app main thread starts with its advertised interactive QoS"
              : "non-app main thread keeps its advertised default QoS");
    const auto bg = qn::apply_policy_state(state, {0, qn::PolicyOp::kSetBackground, 1});
    const auto fg = qn::apply_policy_state(bg, {0, qn::PolicyOp::kSetBackground, 0});
    const auto utility = qn::apply_policy_state(fg, {0, qn::PolicyOp::kSetQos, qn::kQosUtility});
    check(qn::effective_nice_delta(bg) == qn::kNiceBackground && fg == state &&
              qn::effective_nice_delta(utility) == qn::kNiceUtility,
          "backgrounding, resuming and an explicit QoS change take precedence over initial QoS");
  }
  check(qn::target_nice(0, 0, qn::nice_for_qos(qn::main_class(true))) == 0 &&
            qn::effective_nice_delta(qn::pack_state(0, false, false)) == 0,
        "the nice limit still applies and a plain fork resets to base");

  // 1. QoS class -> nice mapping (all 6 classes + 0/invalid) and strict priority order.
  constexpr struct { uint32_t qos; int want; } kMap[] = {
      {0, 0}, {1, 6}, {2, 6}, {3, 2}, {4, 0}, {5, -2}, {6, -4}, {7, 0}, {99, 0}, {~0u, 0},
  };
  bool map_ok = true;
  for (const auto& c : kMap) map_ok &= qn::nice_for_qos(c.qos) == c.want;
  check(map_ok && -8 < qn::kNiceRealtime && qn::kNiceRealtime < qn::kNiceHighPriority &&
            qn::kNiceHighPriority < qn::kNiceUserInteractive &&
            qn::kNiceUserInteractive < qn::kNiceUserInitiated && qn::kNiceUserInitiated < qn::kNiceDefault &&
            qn::kNiceDefault < qn::kNiceUtility && qn::kNiceUtility < qn::kNiceBackground &&
            qn::clamp_nice(-25) == -20 && qn::clamp_nice(25) == 19,
        "nice_for_qos maps classes 1..6 and 0/invalid with strict order -8<-6<-5<-4<-2<0<+2<+6");

  // 2. pthread_priority_t decoding: classes, relpri bounds, flags, override, special bits.
  bool pp_ok = true;
  for (uint32_t q = 1; q <= 6; ++q) {
    const auto d = qn::decode_pthread_priority(make_pp(q, -5, qn::kPrioOvercommitFlag | qn::kPrioCooperativeFlag));
    pp_ok &= (d.qos == q && d.relpri == -5 && d.relpri_valid && d.override_qos == 0);
  }
  const auto ovr = qn::decode_pthread_priority(make_pp(3, 0, qn::kPrioCooperativeFlag, 6));
  const auto ovr_oob = qn::decode_pthread_priority(make_pp(3, 0) | qn::kPrioOverrideQosFlag | (1u << 20));
  check(pp_ok && qn::decode_pthread_priority(make_pp(6, 0)).relpri_valid &&
            qn::decode_pthread_priority(make_pp(6, -15)).relpri_valid &&
            !qn::decode_pthread_priority(make_pp(6, -16)).relpri_valid &&
            !qn::decode_pthread_priority(1u << (8 + 5)).relpri_valid &&
            qn::decode_pthread_priority(qn::kPrioSchedPriFlag | make_pp(6, 0)).qos == 0 &&
            qn::decode_pthread_priority(qn::kPrioEventManagerFlag | make_pp(6, 0)).qos == 0 &&
            qn::decode_pthread_priority(qn::kPthreadStartQosMask & make_pp(6, 0)).qos == 6 &&
            ovr.qos == 3 && ovr.override_qos == 6 && ovr_oob.has_override_bits && ovr_oob.override_qos == 0,
        "decode_pthread_priority handles QoS 1..6, relpri [-15, 0], flags, override, SCHED_PRI/EVENT_MANAGER");

  // 3. bsdthread_ctl SET_SELF decoding and combined state application.
  const auto ui = qn::decode_bsdthread_set_self(make_pp(6, 0), qn::kSetSelfQosFlag | qn::kSetSelfVoucherFlag);
  const auto o_up = qn::decode_bsdthread_set_self(make_pp(3, 0, qn::kPrioCooperativeFlag, 6), qn::kSetSelfQosFlag | qn::kSetSelfQosOverrideFlag);
  const auto o_lo = qn::decode_bsdthread_set_self(make_pp(5, 0, qn::kPrioCooperativeFlag, 2), qn::kSetSelfQosFlag | qn::kSetSelfQosOverrideFlag);
  const auto v_only = qn::decode_bsdthread_set_self(0, qn::kSetSelfVoucherFlag);
  const auto fp = qn::decode_bsdthread_set_self(make_pp(6, 0), qn::kSetSelfQosFlag | qn::kSetSelfFixedPriorityFlag);
  const auto ts = qn::decode_bsdthread_set_self(make_pp(6, 0), qn::kSetSelfQosFlag | qn::kSetSelfTimeshareFlag);
  const uint32_t rt_st = qn::pack_state(0, true, false);
  check(ui.err == 0 && ui.update_qos && ui.qos == 6 && o_up.qos == 6 && o_lo.qos == 5 &&
            v_only.err == 0 && !v_only.update_qos && !v_only.clear_rt &&
            qn::effective_nice_delta(qn::apply_set_self_state(rt_st, ts)) == -4 &&
            qn::effective_nice_delta(qn::apply_set_self_state(rt_st, fp)) == 0 &&
            qn::decode_bsdthread_set_self(0, qn::kSetSelfQosFlag).err == qn::kDarwinEinval &&
            qn::decode_bsdthread_set_self(make_pp(6, -16), qn::kSetSelfQosFlag).err == qn::kDarwinEinval &&
            qn::decode_bsdthread_set_self(make_pp(3, 0, 0, 6), qn::kSetSelfQosFlag).err == qn::kDarwinEinval &&
            qn::decode_bsdthread_set_self(make_pp(3, 0), qn::kSetSelfQosFlag | qn::kSetSelfQosOverrideFlag).err == qn::kDarwinEinval &&
            qn::decode_bsdthread_set_self(make_pp(3, 0, 0, 6), qn::kSetSelfQosOverrideFlag).err == qn::kDarwinEinval,
        "SET_SELF decodes QOS|VOUCHER/OVERRIDE/TIMESHARE/FIXEDPRI and rejects invalid/mismatched args");

  // 4. thread_policy_set decoding and state transitions (RT, standard, extended, QoS, BG, reuse).
  const int32_t tc_ok[4] = {0, 120000, 240000, 1}, tc_bad[4] = {0, 240000, 120000, 1};
  const int32_t tc_pri[5] = {0, 120000, 240000, 1, 97}, ext_ts[1] = {1}, ext_fp[1] = {0};
  const int32_t bg_on[1] = {qn::kPolicyDarwinBg}, bg_off[1] = {0};
  const int32_t qos_ui[2] = {6, 0}, qos_zero[2] = {0, 0}, qos_bad[2] = {0, -1}, qos_oob[2] = {7, 0};
  const auto a_rt = qn::decode_thread_policy_set(qn::kPolicyTimeConstraint, 4, tc_ok);
  const auto a_rt2 = qn::decode_thread_policy_set(qn::kPolicyTimeConstraintWithPriority, 5, tc_pri);
  const auto a_std = qn::decode_thread_policy_set(qn::kPolicyStandard, 0, nullptr);
  const auto a_ext_ts = qn::decode_thread_policy_set(qn::kPolicyStandard, 1, ext_ts);
  const auto a_ext_fp = qn::decode_thread_policy_set(qn::kPolicyStandard, 1, ext_fp);
  const auto a_qos = qn::decode_thread_policy_set(qn::kPolicyQos, 2, qos_ui);
  const auto a_bg1 = qn::decode_thread_policy_set(qn::kPolicyBackground, 1, bg_on);
  const auto a_bg0 = qn::decode_thread_policy_set(qn::kPolicyBackground, 1, bg_off);
  check(a_rt.op == qn::PolicyOp::kSetRealtime && a_rt2.op == qn::PolicyOp::kSetRealtime &&
            a_std.op == qn::PolicyOp::kResetStandard && a_ext_ts.op == qn::PolicyOp::kResetStandard &&
            a_ext_fp.op == qn::PolicyOp::kSetFixed && a_qos.op == qn::PolicyOp::kSetQos && a_qos.value == 6 &&
            a_bg1.op == qn::PolicyOp::kSetBackground && a_bg1.value == 1 && a_bg0.value == 0 &&
            qn::decode_thread_policy_set(qn::kPolicyTimeConstraint, 3, tc_ok).kr == qn::kKernInvalidArgument &&
            qn::decode_thread_policy_set(qn::kPolicyTimeConstraint, 4, tc_bad).kr == qn::kKernInvalidArgument &&
            qn::decode_thread_policy_set(qn::kPolicyTimeConstraintWithPriority, 4, tc_pri).kr == qn::kKernInvalidArgument &&
            qn::decode_thread_policy_set(qn::kPolicyQos, 1, qos_ui).kr == qn::kKernInvalidArgument &&
            qn::decode_thread_policy_set(qn::kPolicyQos, 2, qos_bad).kr == qn::kKernInvalidArgument &&
            qn::decode_thread_policy_set(qn::kPolicyQos, 2, qos_oob).kr == qn::kKernInvalidArgument &&
            qn::decode_thread_policy_set(qn::kPolicyQos, 2, qos_zero).kr == 0 &&
            qn::decode_thread_policy_set(99, 1, ext_ts).op == qn::PolicyOp::kNoop,
        "thread_policy_set decodes RT/standard/extended/QoS/BG and validates counts/bounds");

  const uint32_t rt0 = qn::apply_policy_state(0, a_rt);
  const uint32_t ui_rt = qn::apply_policy_state(qn::apply_policy_state(0, a_qos), a_rt);
  const uint32_t ui_bg = qn::apply_policy_state(qn::apply_policy_state(0, a_qos), a_bg1);
  check(qn::effective_nice_delta(rt0) == -6 && qn::effective_nice_delta(qn::apply_policy_state(rt0, a_std)) == 0 &&
            qn::effective_nice_delta(ui_rt) == -6 &&
            qn::effective_nice_delta(qn::apply_policy_state(ui_rt, a_ext_ts)) == -4 &&
            qn::effective_nice_delta(qn::apply_policy_state(ui_rt, a_ext_fp)) == 0 &&
            qn::effective_nice_delta(ui_bg) == 6 && qn::effective_nice_delta(qn::apply_policy_state(ui_bg, a_bg0)) == -4 &&
            qn::effective_nice_delta(qn::pack_state(qn::kQosDefault, false, false)) == 0 &&
            qn::effective_nice_delta(qn::pack_state(qn::kQosUtility, false, false)) == 2,
        "state transitions cover RT/STANDARD/EXTENDED/DARWIN_BG restore and workqueue reuse");

  // 5. Target nice clamping across non-negative and negative base_nice (-2, -4, -8, -10) and RLIMIT_NICE.
  check(qn::target_nice(0, -20, qn::kNiceRealtime) == -6 &&
            qn::target_nice(0, -20, qn::kNiceUserInteractive) == -4 &&
            qn::target_nice(0, -20, qn::kNiceUserInitiated) == -2 &&
            qn::target_nice(0, -20, qn::kNiceDefault) == 0 &&
            qn::target_nice(0, -20, qn::kNiceUtility) == 2 &&
            qn::target_nice(0, -20, qn::kNiceBackground) == 6 &&
            qn::target_nice(0, -3, qn::kNiceRealtime) == -3 &&
            qn::target_nice(0, -3, qn::kNiceUserInitiated) == -2 &&
            qn::target_nice(-2, -20, qn::kNiceRealtime) == qn::kGuestNiceFloor &&
            qn::target_nice(-2, -20, qn::kNiceUserInteractive) == -6 &&
            qn::target_nice(-2, -20, qn::kNiceUserInitiated) == -4 &&
            qn::target_nice(-2, -20, qn::kNiceDefault) == -2 &&
            qn::target_nice(-2, -20, qn::kNiceUtility) == 0 &&
            qn::target_nice(-2, -20, qn::kNiceBackground) == 4 &&
            qn::target_nice(-4, -20, qn::kNiceRealtime) == qn::kGuestNiceFloor &&
            qn::target_nice(-4, -20, qn::kNiceUserInteractive) == qn::kGuestNiceFloor &&
            qn::target_nice(-4, -20, qn::kNiceUserInitiated) == -6 &&
            qn::target_nice(-4, -20, qn::kNiceDefault) == -4 &&
            qn::target_nice(-4, -20, qn::kNiceUtility) == -2 &&
            qn::target_nice(-4, -20, qn::kNiceBackground) == 2 &&
            qn::target_nice(-4, -5, qn::kNiceRealtime) == -5 &&
            qn::target_nice(-8, -20, qn::kNiceRealtime) == -8 &&
            qn::target_nice(-8, -20, qn::kNiceUserInteractive) == -8 &&
            qn::target_nice(-8, -20, qn::kNiceUserInitiated) == -8 &&
            qn::target_nice(-8, -20, qn::kNiceDefault) == -8 &&
            qn::target_nice(-8, -20, qn::kNiceUtility) == -6 &&
            qn::target_nice(-8, -20, qn::kNiceBackground) == -2 &&
            qn::target_nice(-10, -20, qn::kNiceRealtime) == -10 &&
            qn::target_nice(-10, -20, qn::kNiceDefault) == -10 &&
            qn::target_nice(-10, -20, qn::kNiceUtility) == -8 &&
            qn::target_nice(-10, -20, qn::kNiceBackground) == -4 &&
            qn::target_nice(16, -20, qn::kNiceBackground) == 19 &&
            qn::target_nice(16, -20, qn::kNiceRealtime) == 10,
        "target_nice keeps guest boosts at/above -7 (or base_nice when <= -7) and preserves demotions");

  // 6. Workqueue/workloop request QoS keeps base QoS for guest upcall while scheduling at override QoS.
  const auto wq_up = qn::decode_workq_request_qos(make_pp(qn::kQosUtility, 0, qn::kPrioOvercommitFlag, qn::kQosUserInteractive));
  const auto wq_lo = qn::decode_workq_request_qos(make_pp(qn::kQosUserInitiated, 0, 0, qn::kQosBackground));
  const auto wq_def_ovr = qn::decode_workq_request_qos(make_pp(0, 0, 0, qn::kQosUserInteractive));
  const auto wq_def = qn::decode_workq_request_qos(0);
  const auto wq_bg = qn::decode_workq_request_qos(make_pp(qn::kQosBackground, 0));
  const auto wq_sched = qn::decode_workq_request_qos(qn::kPrioSchedPriFlag | make_pp(qn::kQosUtility, 0, 0, qn::kQosUserInteractive));
  check(wq_up.upcall_qos == qn::kQosUtility && wq_up.sched_qos == qn::kQosUserInteractive &&
            qn::nice_for_qos(wq_up.upcall_qos) == qn::kNiceUtility &&
            qn::nice_for_qos(wq_up.sched_qos) == qn::kNiceUserInteractive &&
            wq_lo.upcall_qos == qn::kQosUserInitiated && wq_lo.sched_qos == qn::kQosUserInitiated &&
            wq_def_ovr.upcall_qos == qn::kQosDefault && wq_def_ovr.sched_qos == qn::kQosUserInteractive &&
            wq_def.upcall_qos == qn::kQosDefault && wq_def.sched_qos == qn::kQosDefault &&
            wq_bg.upcall_qos == qn::kQosBackground && wq_bg.sched_qos == qn::kQosBackground &&
            wq_sched.upcall_qos == qn::kQosDefault && wq_sched.sched_qos == qn::kQosDefault,
        "decode_workq_request_qos keeps base QoS for upcall queue selection and uses override for host nice");

  // 7. Importance -> nice mapping across every XNU priority band boundary and clamping.
  constexpr struct { int32_t imp; int want; } kImpMap[] = {
      {INT32_MIN, qn::kNiceBackground}, {-128, qn::kNiceBackground}, {-127, qn::kNiceBackground},
      {-32, qn::kNiceBackground},       {-31, qn::kNiceBackground},  {-27, qn::kNiceBackground},
      {-26, qn::kNiceUtility},          {-16, qn::kNiceUtility},     {-11, qn::kNiceUtility},
      {-10, qn::kNiceDefault},          {0, qn::kNiceDefault},       {5, qn::kNiceDefault},
      {6, qn::kNiceUserInitiated},      {14, qn::kNiceUserInitiated},
      {15, qn::kNiceUserInteractive},   {16, qn::kNiceUserInteractive},
      {17, qn::kNiceHighPriority},      {32, qn::kNiceHighPriority}, {96, qn::kNiceHighPriority},
      {127, qn::kNiceHighPriority},     {128, qn::kNiceHighPriority}, {INT32_MAX, qn::kNiceHighPriority},
  };
  bool imp_ok = true;
  for (const auto& c : kImpMap) imp_ok &= qn::nice_for_importance(c.imp) == c.want;
  check(imp_ok && qn::unpack_importance(qn::pack_state(0, false, false, -127)) == -127 &&
            qn::unpack_importance(qn::pack_state(0, false, false, -31)) == -31 &&
            qn::unpack_importance(qn::pack_state(0, false, false, 0)) == 0 &&
            qn::unpack_importance(qn::pack_state(0, false, false, 32)) == 32 &&
            qn::unpack_importance(qn::pack_state(0, false, false, 127)) == 127 &&
            qn::unpack_importance(qn::pack_state(0, false, false, -500)) == -127 &&
            qn::unpack_importance(qn::pack_state(0, false, false, 500)) == 127 &&
            qn::target_nice(0, -20, qn::kNiceHighPriority) == -5 &&
            qn::target_nice(0, -3, qn::kNiceHighPriority) == -3 &&
            qn::target_nice(-2, -20, qn::kNiceHighPriority) == qn::kGuestNiceFloor &&
            qn::target_nice(-4, -20, qn::kNiceHighPriority) == qn::kGuestNiceFloor &&
            qn::target_nice(-8, -20, qn::kNiceHighPriority) == -8,
        "nice_for_importance maps all XNU priority bands, clamps overflow, and respects guest nice floor");

  // 8. THREAD_PRECEDENCE_POLICY decoding and interactions with QoS, fixed, RT, BG, and reuse.
  const int32_t imp_hi[1] = {32}, imp_ui[1] = {16}, imp_lo[1] = {-16}, imp_max[1] = {INT32_MAX}, imp_min[1] = {INT32_MIN};
  const auto a_prec_hi = qn::decode_thread_policy_set(qn::kPolicyPrecedence, 1, imp_hi);
  const auto a_prec_ui = qn::decode_thread_policy_set(qn::kPolicyPrecedence, 1, imp_ui);
  const auto a_prec_lo = qn::decode_thread_policy_set(qn::kPolicyPrecedence, 1, imp_lo);
  const auto a_prec_max = qn::decode_thread_policy_set(qn::kPolicyPrecedence, 1, imp_max);
  const auto a_prec_min = qn::decode_thread_policy_set(qn::kPolicyPrecedence, 1, imp_min);
  const uint32_t app_st = qn::pack_state(qn::main_class(true), false, false);
  const uint32_t fixed_then_prec = qn::apply_policy_state(qn::apply_policy_state(app_st, a_ext_fp), a_prec_hi);
  const uint32_t prec_then_fixed = qn::apply_policy_state(qn::apply_policy_state(app_st, a_prec_hi), a_ext_fp);
  const uint32_t rt_with_prec = qn::apply_policy_state(rt0, a_prec_hi);
  const uint32_t prec_bg = qn::apply_policy_state(prec_then_fixed, a_bg1);
  const uint32_t prec_qos = qn::apply_policy_state(prec_then_fixed, {0, qn::PolicyOp::kSetQos, qn::kQosUtility});
  const uint32_t prec_qos_clear = qn::apply_policy_state(prec_qos, {0, qn::PolicyOp::kSetQos, 0});
  const auto fp_only = qn::decode_bsdthread_set_self(0, qn::kSetSelfFixedPriorityFlag);
  check(a_prec_hi.kr == 0 && a_prec_hi.op == qn::PolicyOp::kSetPrecedence && a_prec_hi.importance == 32 &&
            a_prec_ui.importance == 16 && a_prec_lo.importance == -16 &&
            a_prec_max.importance == qn::kMaxPri && a_prec_min.importance == -qn::kMaxPri &&
            qn::decode_thread_policy_set(qn::kPolicyPrecedence, 0, nullptr).kr == qn::kKernInvalidArgument &&
            qn::effective_nice_delta(fixed_then_prec) == qn::kNiceHighPriority &&
            qn::effective_nice_delta(prec_then_fixed) == qn::kNiceHighPriority &&
            qn::effective_nice_delta(qn::apply_policy_state(app_st, a_prec_lo)) == qn::kNiceUtility &&
            qn::effective_nice_delta(rt_with_prec) == qn::kNiceRealtime &&
            qn::effective_nice_delta(qn::apply_policy_state(rt_with_prec, a_std)) == qn::kNiceHighPriority &&
            qn::effective_nice_delta(prec_bg) == qn::kNiceBackground &&
            qn::effective_nice_delta(qn::apply_policy_state(prec_bg, a_bg0)) == qn::kNiceHighPriority &&
            qn::effective_nice_delta(prec_qos) == qn::kNiceUtility &&
            qn::effective_nice_delta(prec_qos_clear) == qn::kNiceHighPriority &&
            qn::effective_nice_delta(qn::apply_set_self_state(prec_qos, fp_only)) == qn::kNiceHighPriority,
        "THREAD_PRECEDENCE_POLICY clears QoS, survives kSetFixed/RT/BG, and yields to explicit QoS");

  // 9. bsdthread_create PTHREAD_START_SETSCHED and PTHREAD_START_QOSCLASS decoding.
  auto make_setsched = [](uint32_t policy, uint32_t pri) {
    return 0x01000000u | qn::kPthreadStartSetSched |
           ((policy & qn::kPthreadStartPolicyMask) << qn::kPthreadStartPolicyShift) |
           (pri & qn::kPthreadStartImportanceMask);
  };
  const uint32_t s_rr63 = qn::decode_bsdthread_create_state(make_setsched(qn::kPolicyRr, 63));
  const uint32_t s_fifo48 = qn::decode_bsdthread_create_state(make_setsched(qn::kPolicyFifo, 48));
  const uint32_t s_ts47 = qn::decode_bsdthread_create_state(make_setsched(qn::kPolicyTimeshare, 47));
  const uint32_t s_rr37 = qn::decode_bsdthread_create_state(make_setsched(qn::kPolicyRr, 37));
  const uint32_t s_ts31 = qn::decode_bsdthread_create_state(make_setsched(qn::kPolicyTimeshare, 31));
  const uint32_t s_ts15 = qn::decode_bsdthread_create_state(make_setsched(qn::kPolicyTimeshare, 15));
  const uint32_t s_ts0 = qn::decode_bsdthread_create_state(make_setsched(qn::kPolicyTimeshare, 0));
  const uint32_t s_rr100 = qn::decode_bsdthread_create_state(make_setsched(qn::kPolicyRr, 100));
  const uint32_t s_both = qn::decode_bsdthread_create_state(
      make_setsched(qn::kPolicyRr, 63) | qn::kPthreadStartQosClass);
  const uint32_t s_qos_ui = qn::decode_bsdthread_create_state(
      0x01000000u | qn::kPthreadStartQosClass | (make_pp(qn::kQosUserInteractive, 0) & qn::kPthreadStartQosMask));
  const uint32_t s_qos_util = qn::decode_bsdthread_create_state(
      0x01000000u | qn::kPthreadStartQosClass | (make_pp(qn::kQosUtility, 0) & qn::kPthreadStartQosMask));
  check(qn::effective_nice_delta(s_rr63) == qn::kNiceHighPriority &&
            qn::effective_nice_delta(s_fifo48) == qn::kNiceHighPriority &&
            qn::effective_nice_delta(s_ts47) == qn::kNiceUserInteractive &&
            qn::effective_nice_delta(s_rr37) == qn::kNiceUserInitiated &&
            qn::effective_nice_delta(s_ts31) == qn::kNiceDefault &&
            qn::effective_nice_delta(s_ts15) == qn::kNiceUtility &&
            qn::effective_nice_delta(s_ts0) == qn::kNiceBackground &&
            qn::effective_nice_delta(s_rr100) == qn::kNiceHighPriority &&
            qn::effective_nice_delta(s_both) == qn::kNiceHighPriority &&
            qn::effective_nice_delta(s_qos_ui) == qn::kNiceUserInteractive &&
            qn::effective_nice_delta(s_qos_util) == qn::kNiceUtility &&
            qn::decode_bsdthread_create_state(0x01000000u) == 0u,
        "decode_bsdthread_create_state handles PTHREAD_START_SETSCHED and PTHREAD_START_QOSCLASS");

  // 10. Legacy thread_policy (3616 / pthread_setschedparam) and thread_set_policy (3624).
  const int32_t rr63[2] = {63, 10}, rr97[2] = {97, 10}, ts47[1] = {47}, fifo15[1] = {15};
  const int32_t ts0[1] = {0}, bad_lo[1] = {-1}, bad_hi[1] = {128}, lim63[1] = {63};
  const auto lp_rr63 = qn::decode_thread_policy(qn::kPolicyRr, 2, rr63);
  const auto lp_rr97 = qn::decode_thread_policy(qn::kPolicyRr, 2, rr97);
  const auto lp_ts47 = qn::decode_thread_policy(qn::kPolicyTimeshare, 1, ts47);
  const auto lp_fifo15 = qn::decode_thread_policy(qn::kPolicyFifo, 1, fifo15);
  const auto lp_ts0 = qn::decode_thread_policy(qn::kPolicyTimeshare, 1, ts0);
  const auto sp_rr63 = qn::decode_thread_set_policy(qn::kPolicyRr, 2, rr63, 1, lim63);
  const auto sp_fifo15 = qn::decode_thread_set_policy(qn::kPolicyFifo, 1, fifo15, 1, lim63);
  check(lp_rr63.kr == 0 && lp_rr63.op == qn::PolicyOp::kSetLegacyPolicy && lp_rr63.importance == 32 &&
            lp_rr97.kr == 0 && lp_rr97.importance == 32 &&
            lp_ts47.kr == 0 && lp_ts47.importance == 16 &&
            lp_fifo15.kr == 0 && lp_fifo15.importance == -16 &&
            lp_ts0.kr == 0 && lp_ts0.importance == -31 &&
            sp_rr63.kr == 0 && sp_rr63.op == qn::PolicyOp::kSetLegacyPolicy && sp_rr63.importance == 32 &&
            sp_fifo15.kr == 0 && sp_fifo15.importance == -16 &&
            qn::decode_thread_policy(99, 1, ts47).kr == qn::kKernInvalidPolicy &&
            qn::decode_thread_policy(qn::kPolicyRr, 1, rr63).kr == qn::kKernInvalidArgument &&
            qn::decode_thread_policy(qn::kPolicyTimeshare, 2, rr63).kr == qn::kKernInvalidArgument &&
            qn::decode_thread_policy(qn::kPolicyFifo, 1, nullptr).kr == qn::kKernInvalidArgument &&
            qn::decode_thread_policy(qn::kPolicyTimeshare, 1, bad_lo).kr == qn::kKernInvalidArgument &&
            qn::decode_thread_policy(qn::kPolicyTimeshare, 1, bad_hi).kr == qn::kKernInvalidArgument &&
            qn::decode_thread_set_policy(99, 1, ts47, 1, lim63).kr == qn::kKernInvalidArgument &&
            qn::decode_thread_set_policy(qn::kPolicyRr, 1, rr63, 1, lim63).kr == qn::kKernInvalidArgument &&
            qn::decode_thread_set_policy(qn::kPolicyTimeshare, 1, ts47, 0, lim63).kr == qn::kKernInvalidArgument &&
            qn::decode_thread_set_policy(qn::kPolicyTimeshare, 1, ts47, 1, bad_hi).kr == qn::kKernInvalidArgument &&
            qn::effective_nice_delta(qn::apply_policy_state(app_st, lp_rr63)) == qn::kNiceHighPriority &&
            qn::effective_nice_delta(qn::apply_policy_state(app_st, lp_fifo15)) == qn::kNiceUtility &&
            qn::apply_policy_state(rt0, lp_rr63) == rt0 &&
            qn::effective_nice_delta(qn::apply_policy_state(ui_bg, lp_rr63)) == qn::kNiceBackground &&
            qn::effective_nice_delta(qn::apply_policy_state(qn::apply_policy_state(ui_bg, lp_rr63), a_bg0)) ==
                qn::kNiceHighPriority,
        "decode_thread_policy/set_policy validate args, clamp user priority, clear QoS, and preserve RT/BG");

  printf("qosnicetest: %s\n", failures ? "FAIL" : "PASS");
  return failures ? 1 : 0;
}
