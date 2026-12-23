// SPDX-License-Identifier: GPL-3.0-or-later

// Pure XNU QoS / Mach thread policy decoding and Linux nice delta mapping.
// Constants follow XNU bsd/pthread/{bsdthread,priority}_private.h,
// osfmk/mach/{policy,thread_policy,thread_policy_private}.h, and osfmk/kern/sched.h.
#pragma once
#include <cstdint>

namespace idroid::qos_nice {

enum : uint32_t {
  kQosUnspecified = 0, kQosMaintenance = 1, kQosBackground = 2, kQosUtility = 3,
  kQosDefault = 4, kQosUserInitiated = 5, kQosUserInteractive = 6, kQosLast = 7,
  kPrioOvercommitFlag = 0x80000000u, kPrioSchedPriFlag = 0x20000000u,
  kPrioCooperativeFlag = 0x08000000u, kPrioEventManagerFlag = 0x02000000u,
  kPrioOverrideQosFlag = 0x00800000u, kPrioValidQosClassMask = 0x00003f00u,
  kPrioQosClassShift = 8, kPrioOverrideQosMask = 0x003fc000u, kPrioQosOverrideShift = 14,
  kPrioRelpriMask = 0x000000ffu,
  kPthreadStartSetSched = 0x02000000u, kPthreadStartQosClass = 0x08000000u,
  kPthreadStartQosMask = 0x00ffffffu, kPthreadStartPolicyShift = 16,
  kPthreadStartPolicyMask = 0xffu, kPthreadStartImportanceMask = 0xffffu,
  kStateQosMask = 0x7u, kStateRealtimeBit = 0x10u, kStateBackgroundBit = 0x20u,
  kStateImportanceShift = 8, kStateImportanceMask = 0xff00u,
  kPolicyStandard = 1, kPolicyTimeConstraint = 2, kPolicyPrecedence = 3, kPolicyAffinity = 4,
  kPolicyBackground = 5, kPolicyLatencyQos = 7, kPolicyThroughputQos = 8, kPolicyQos = 9,
  kPolicyTimeConstraintWithPriority = 10, kThreadPolicyStateMax = 16,
  kPolicyTimeshare = 1, kPolicyRr = 2, kPolicyFifo = 4,
  kPolicyTimeshareBaseCount = 1, kPolicyRrBaseCount = 2, kPolicyFifoBaseCount = 1,
  kPolicyBaseMax = 5, kPolicyLimitMax = 1,
};
enum : uint64_t {
  kCtlSetSelf = 0x100, kCtlQosMaxParallelism = 0x800,
  kSetSelfQosFlag = 0x01, kSetSelfVoucherFlag = 0x02, kSetSelfFixedPriorityFlag = 0x04,
  kSetSelfTimeshareFlag = 0x08, kSetSelfQosOverrideFlag = 0x40,
};
// Deltas relative to base nice (0 on Android); host display/touch/audio stay at -8.
inline constexpr int kNiceRealtime = -6, kNiceHighPriority = -5, kNiceUserInteractive = -4;
inline constexpr int kNiceUserInitiated = -2, kNiceDefault = 0, kNiceUtility = 2, kNiceBackground = 6;
inline constexpr int kGuestNiceFloor = -7;
inline constexpr int kMinRelpri = -15, kDarwinEinval = 22;
// XNU osfmk/kern/sched.h user-thread priority bands (BASEPRI_DEFAULT = 31, MAXPRI_USER = 63).
inline constexpr int32_t kMinPri = 0, kMaxPriThrottle = 4, kBasePriUtility = 20, kBasePriDefault = 31;
inline constexpr int32_t kBasePriUserInitiated = 37, kBasePriUserInteractive = 46, kBasePriControl = 48;
inline constexpr int32_t kMaxPriUser = 63, kMaxPri = 127;
inline constexpr int32_t kPolicyDarwinBg = 0x1000;
inline constexpr int32_t kKernSuccess = 0, kKernInvalidArgument = 4, kKernInvalidPolicy = 28;

enum class PolicyOp : uint8_t {
  kNoop = 0, kSetRealtime, kResetStandard, kSetFixed, kSetQos, kSetBackground,
  kSetPrecedence, kSetLegacyPolicy,
};
struct PolicyAction {
  int32_t kr = kKernSuccess;
  PolicyOp op = PolicyOp::kNoop;
  uint32_t value = 0;
  int32_t importance = 0;
};
struct DecodedPriority { uint32_t qos = 0, override_qos = 0; int relpri = 0; bool relpri_valid = false, has_override_bits = false; };
struct WorkqRequestQos { uint32_t upcall_qos = kQosDefault, sched_qos = kQosDefault; };
struct SetSelfAction { int err = 0; uint32_t qos = 0; bool update_qos = false, clear_rt = false, opt_out_qos = false; };

constexpr int clamp_nice(int v) { return v < -20 ? -20 : (v > 19 ? 19 : v); }
// Keep guest boosts strictly behind host display/touch/audio (-8) even when base_nice < 0;
// when base_nice is already at or below kGuestNiceFloor, cap boosts at base_nice so higher
// QoS never goes below default while positive demotions still raise nice.
constexpr int target_nice(int base_nice, int min_nice, int delta) {
  const int base = clamp_nice(base_nice);
  int target = clamp_nice(base + delta);
  const int floor = base < kGuestNiceFloor ? base : kGuestNiceFloor;
  if (target < floor) target = floor;
  if (target < min_nice) target = min_nice;
  return clamp_nice(target);
}
constexpr int nice_for_qos(uint32_t qos) {
  return qos == kQosMaintenance || qos == kQosBackground ? kNiceBackground
         : qos == kQosUtility ? kNiceUtility
         : qos == kQosUserInitiated ? kNiceUserInitiated
         : qos == kQosUserInteractive ? kNiceUserInteractive : kNiceDefault;
}
constexpr int32_t clamp_importance(int32_t imp) {
  return imp < -kMaxPri ? -kMaxPri : (imp > kMaxPri ? kMaxPri : imp);
}
// Matches XNU thread_recompute_priority: base_pri = clamp(BASEPRI_DEFAULT + clamp(importance, -MAXPRI, MAXPRI), 0, MAXPRI_USER).
constexpr int nice_for_importance(int32_t imp) {
  int32_t pri = kBasePriDefault + clamp_importance(imp);
  if (pri < kMinPri) pri = kMinPri;
  if (pri > kMaxPriUser) pri = kMaxPriUser;
  if (pri >= kBasePriControl) return kNiceHighPriority;
  if (pri >= kBasePriUserInteractive) return kNiceUserInteractive;
  if (pri >= kBasePriUserInitiated) return kNiceUserInitiated;
  if (pri > kBasePriUtility) return kNiceDefault;
  if (pri > kMaxPriThrottle) return kNiceUtility;
  return kNiceBackground;
}
// The initial class bsdthread_register reports to libpthread, with relative priority zero.
constexpr uint32_t main_class(bool app) { return app ? kQosUserInteractive : kQosDefault; }
constexpr uint32_t main_priority(bool app) {
  return (1u << (kPrioQosClassShift + main_class(app) - 1)) | kPrioRelpriMask;
}
constexpr uint32_t pack_state(uint32_t qos, bool rt, bool bg, int32_t importance = 0) {
  const uint32_t imp = static_cast<uint8_t>(static_cast<int8_t>(clamp_importance(importance)));
  return (qos < kQosLast ? qos : 0u) | (rt ? kStateRealtimeBit : 0u) | (bg ? kStateBackgroundBit : 0u) |
         (imp << kStateImportanceShift);
}
constexpr int32_t unpack_importance(uint32_t st) {
  return static_cast<int8_t>((st & kStateImportanceMask) >> kStateImportanceShift);
}
constexpr uint32_t with_importance(uint32_t st, int32_t importance) {
  const uint32_t imp = static_cast<uint8_t>(static_cast<int8_t>(clamp_importance(importance)));
  return (st & ~kStateImportanceMask) | (imp << kStateImportanceShift);
}
constexpr int effective_nice_delta(uint32_t st) {
  if (st & kStateBackgroundBit) return kNiceBackground;
  if (st & kStateRealtimeBit) return kNiceRealtime;
  const uint32_t qos = st & kStateQosMask;
  return qos ? nice_for_qos(qos) : nice_for_importance(unpack_importance(st));
}
constexpr uint32_t apply_policy_state(uint32_t st, PolicyAction act) {
  switch (act.op) {
    case PolicyOp::kSetRealtime: return st | kStateRealtimeBit;
    case PolicyOp::kResetStandard: return st & ~kStateRealtimeBit;
    case PolicyOp::kSetFixed: return st & ~(kStateRealtimeBit | kStateQosMask);
    case PolicyOp::kSetQos: return (st & ~kStateQosMask) | (act.value < kQosLast ? act.value : 0u);
    case PolicyOp::kSetBackground: return act.value ? (st | kStateBackgroundBit) : (st & ~kStateBackgroundBit);
    case PolicyOp::kSetPrecedence: return with_importance(st & ~kStateQosMask, act.importance);
    case PolicyOp::kSetLegacyPolicy:
      return (st & kStateRealtimeBit) ? st : with_importance(st & ~kStateQosMask, act.importance);
    default: return st;
  }
}
constexpr uint32_t apply_set_self_state(uint32_t st, SetSelfAction act) {
  if (act.update_qos) st = (st & ~kStateQosMask) | (act.qos < kQosLast ? act.qos : 0u);
  if (act.clear_rt) st &= ~(kStateRealtimeBit | (act.opt_out_qos ? kStateQosMask : 0u));
  return st;
}

inline DecodedPriority decode_pthread_priority(uint64_t pp) {
  DecodedPriority out{};
  const uint32_t p = static_cast<uint32_t>(pp);
  if (p & (kPrioSchedPriFlag | kPrioEventManagerFlag)) return out;
  if (const uint32_t qb = (p & kPrioValidQosClassMask) >> kPrioQosClassShift) {
    out.qos = static_cast<uint32_t>(__builtin_ctz(qb)) + 1u;
    out.relpri = static_cast<int>(static_cast<int8_t>(p & kPrioRelpriMask)) + 1;
    out.relpri_valid = out.relpri <= 0 && out.relpri >= kMinRelpri;
  }
  if (p & kPrioOverrideQosFlag) {
    if (const uint32_t ob = (p & kPrioOverrideQosMask) >> kPrioQosOverrideShift) {
      out.has_override_bits = true;
      const uint32_t oq = static_cast<uint32_t>(__builtin_ctz(ob)) + 1u;
      if (oq < kQosLast) out.override_qos = oq;
    }
  }
  return out;
}

inline WorkqRequestQos decode_workq_request_qos(uint64_t pp) {
  const DecodedPriority d = decode_pthread_priority(pp);
  const uint32_t base = d.qos ? d.qos : kQosDefault;
  return {base, d.override_qos > base ? d.override_qos : base};
}

inline SetSelfAction decode_bsdthread_set_self(uint64_t priority, uint64_t flags) {
  SetSelfAction act{};
  if (flags & (kSetSelfQosFlag | kSetSelfQosOverrideFlag)) {
    if (!(flags & kSetSelfQosFlag)) return {kDarwinEinval};
    const DecodedPriority d = decode_pthread_priority(priority);
    if (!d.qos || !d.relpri_valid) return {kDarwinEinval};
    uint32_t eff = d.qos;
    if (flags & kSetSelfQosOverrideFlag) {
      if (!d.override_qos) return {kDarwinEinval};
      if (d.override_qos > eff) eff = d.override_qos;
    } else if (d.has_override_bits) return {kDarwinEinval};
    act.update_qos = true;
    act.qos = eff;
  }
  if (flags & kSetSelfFixedPriorityFlag) act.clear_rt = act.opt_out_qos = true;
  else if (flags & kSetSelfTimeshareFlag) act.clear_rt = true;
  return act;
}

inline uint32_t decode_bsdthread_create_state(uint32_t flags) {
  if (flags & kPthreadStartSetSched) {
    const int32_t pri = static_cast<int32_t>(flags & kPthreadStartImportanceMask);
    return pack_state(kQosUnspecified, false, false, pri - kBasePriDefault);
  }
  if (flags & kPthreadStartQosClass)
    return pack_state(decode_pthread_priority(flags & kPthreadStartQosMask).qos, false, false);
  return 0u;
}

constexpr uint32_t legacy_policy_base_count(int32_t policy) {
  return policy == kPolicyTimeshare ? kPolicyTimeshareBaseCount
         : policy == kPolicyRr ? kPolicyRrBaseCount
         : policy == kPolicyFifo ? kPolicyFifoBaseCount : 0u;
}

inline PolicyAction decode_thread_policy(int32_t policy, uint32_t count, const int32_t* base) {
  const uint32_t need = legacy_policy_base_count(policy);
  if (!need) return {kKernInvalidPolicy};
  if (count != need || !base) return {kKernInvalidArgument};
  const int32_t pri = base[0];
  if (pri < kMinPri || pri > kMaxPri) return {kKernInvalidArgument};
  const int32_t clamped = pri > kMaxPriUser ? kMaxPriUser : pri;
  return {kKernSuccess, PolicyOp::kSetLegacyPolicy, 0u, clamped - kBasePriDefault};
}

inline PolicyAction decode_thread_set_policy(int32_t policy, uint32_t base_count, const int32_t* base,
                                             uint32_t limit_count, const int32_t* limit) {
  const uint32_t need = legacy_policy_base_count(policy);
  if (!need || base_count != need || !base || limit_count != kPolicyLimitMax || !limit)
    return {kKernInvalidArgument};
  const int32_t pri = base[0], max_pri = limit[0];
  if (pri < kMinPri || pri > kMaxPri || max_pri < kMinPri || max_pri > kMaxPri)
    return {kKernInvalidArgument};
  const int32_t clamped = pri > kMaxPriUser ? kMaxPriUser : pri;
  return {kKernSuccess, PolicyOp::kSetLegacyPolicy, 0u, clamped - kBasePriDefault};
}

inline PolicyAction decode_thread_policy_set(uint32_t flavor, uint32_t count, const int32_t* words) {
  if (count > 0 && !words) return {kKernInvalidArgument};
  switch (flavor) {
    case kPolicyStandard:  // THREAD_STANDARD_POLICY (0) / THREAD_EXTENDED_POLICY (1)
      return {kKernSuccess, (count == 0 || words[0] != 0) ? PolicyOp::kResetStandard : PolicyOp::kSetFixed};
    case kPolicyTimeConstraint:
    case kPolicyTimeConstraintWithPriority: {
      const uint32_t need = flavor == kPolicyTimeConstraint ? 4u : 5u;
      return (count < need || static_cast<uint32_t>(words[2]) < static_cast<uint32_t>(words[1]))
                 ? PolicyAction{kKernInvalidArgument} : PolicyAction{kKernSuccess, PolicyOp::kSetRealtime};
    }
    case kPolicyBackground:
      return count < 1 ? PolicyAction{kKernInvalidArgument}
                       : PolicyAction{kKernSuccess, PolicyOp::kSetBackground, words[0] == kPolicyDarwinBg ? 1u : 0u};
    case kPolicyQos:
      return (count < 2 || words[0] < 0 || words[0] >= static_cast<int32_t>(kQosLast) ||
              words[1] > 0 || words[1] < kMinRelpri || (words[0] == 0 && words[1] != 0))
                 ? PolicyAction{kKernInvalidArgument}
                 : PolicyAction{kKernSuccess, PolicyOp::kSetQos, static_cast<uint32_t>(words[0])};
    case kPolicyPrecedence:
      return count < 1 ? PolicyAction{kKernInvalidArgument}
                       : PolicyAction{kKernSuccess, PolicyOp::kSetPrecedence, 0u, clamp_importance(words[0])};
    case kPolicyAffinity: case kPolicyLatencyQos: case kPolicyThroughputQos:
      return count < 1 ? PolicyAction{kKernInvalidArgument} : PolicyAction{};
    default: return {};
  }
}

}  // namespace idroid::qos_nice
