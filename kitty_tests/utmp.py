import subprocess

from kitty.fast_data_types import num_users

from .base import BaseTest, is_windows


class UTMPTest(BaseTest):
    def test_num_users(self):
        if is_windows:  # Git for Windows has who, but there is no utmp
            self.skipTest('Windows has no utmp')
        # who is the control
        try:
            expected = subprocess.check_output(['who']).decode('utf-8').count('\n')
        except FileNotFoundError:
            self.skipTest('No who executable cannot verify num_users')
        else:
            self.ae(num_users(), expected)
