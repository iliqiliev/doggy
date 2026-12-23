package utils

import "strings"

// The shared MIME info cache of freedesktop.org does not exist on Windows,
// these give what the other platforms give without it.

func HaveMimeCache() bool                      { return false }
func MimeTypeFromCache(filename string) string { return "" }

// Always contains at least the specified MIME type
func MimeTypeAliases(mime string) []string { return []string{mime} }

// The MIME type followed by text/plain for other text types
func MimeTypeAncestors(mime string) []string {
	if strings.HasPrefix(mime, "text/") && mime != "text/plain" {
		return []string{mime, "text/plain"}
	}
	return []string{mime}
}
