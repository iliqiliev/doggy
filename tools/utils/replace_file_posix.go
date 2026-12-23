//go:build !windows

package utils

import "os"

// Rename src to dest, replacing any file at dest
func ReplaceFile(src, dest string) error { return os.Rename(src, dest) }
