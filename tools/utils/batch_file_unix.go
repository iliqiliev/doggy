//go:build !windows

package utils

import "os/exec"

// QuoteForBatchFile does nothing, only Windows has batch files
func QuoteForBatchFile(c *exec.Cmd) error { return nil }
