package choose_files

import "testing"

func make_fifo(t *testing.T, path string) {
	t.Helper()
	t.Skip("Windows has no FIFOs")
}

func unblock_fifo(path string) {}
