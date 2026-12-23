# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the Test workflow's path filter on source-only pull requests."""

import os
from pathlib import Path
import re
import subprocess
import tempfile
import textwrap
import unittest

WORKFLOW = Path(__file__).resolve().parents[1] / '.github/workflows/test.yml'


class TestPlan(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        source = WORKFLOW.read_text(encoding='utf-8')
        match = re.search(r'^      - id: filter\n        run: \|\n((?:^          .*\n)+)',
                          source, re.MULTILINE)
        if match is None:
            raise AssertionError('Test workflow plan/filter run block not found')
        cls.plan = textwrap.dedent(match[1])

    def gates(self, path):
        with tempfile.TemporaryDirectory() as directory:
            repo = Path(directory)

            def git(*args):
                subprocess.run(['git', '-c', 'user.name=Test', '-c', 'user.email=test@example.invalid',
                                '-c', 'commit.gpgsign=false', *args], cwd=repo, check=True,
                               capture_output=True, text=True, timeout=10)

            git('init', '-q')
            git('commit', '--allow-empty', '-m', 'base')
            target = repo / path
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text('synthetic change\n', encoding='utf-8')
            git('add', '--', path)
            git('commit', '-m', 'source-only change')
            output = repo / 'workflow-output'
            subprocess.run(['bash', '-e', '-c', self.plan], cwd=repo, check=True,
                           capture_output=True, text=True, timeout=10,
                           env=dict(os.environ, GITHUB_EVENT_NAME='pull_request', GITHUB_OUTPUT=str(output)))
            return dict(row.split('=', 1) for row in output.read_text(encoding='utf-8').splitlines())

    def test_changed_sources_select_host_python_alongside_other_checks(self):
        for path, expected in (
            ('app/src/dev/idroid/panel/Gpu.java', ('android',)),
            ('app/src/dev/idroid/panel/NetworkLink.java', ('android',)),
            ('app/src/dev/idroid/panel/PanelView.java', ('android',)),
            ('fw/isa_census.py', ()),
            ('guest/dns/idroid-dns.c', ()),
            ('gpu/host/gpu-host.cpp', ('host',)),
            ('gpu/host/control_wait.hpp', ('host',)),
            ('kernel/gpu.cpp', ('guest', 'bench', 'host')),
            ('tests/host/queuewaiterstest.cpp', ('host',)),
            ('tests/host/surfacewritestest.cpp', ('host',)),
        ):
            with self.subTest(path=path):
                actual = self.gates(path)
                self.assertEqual(actual['host_py'], 'true')
                for gate in expected:
                    self.assertEqual(actual[gate], 'true')

    def test_the_installers_encoder_selects_what_a_kernel_source_does(self):
        # kernel/codesign_der.h includes it: a change to it is a change to ikernel.
        actual = self.gates('guest/installer/adhoc_sign.h')
        for gate in ('guest', 'bench', 'host'):
            self.assertEqual(actual[gate], 'true')
        other = self.gates('guest/installer/pkg_spawn.h')
        self.assertEqual(other['bench'], 'false')

    def test_a_docker_script_selects_the_bash_32_check(self):
        actual = self.gates("docker/entrypoint.sh")
        self.assertEqual(actual["bash32"], "true")
        self.assertEqual(actual["host_py"], "false")

    def test_unrelated_docs_do_not_select_host_python(self):
        self.assertEqual(self.gates('docs/development.md')['host_py'], 'false')

    def test_existing_test_file_still_selects_host_python(self):
        self.assertEqual(self.gates('tests/host/test_cpu_refresh_limit.py')['host_py'], 'true')


if __name__ == '__main__':
    unittest.main()
