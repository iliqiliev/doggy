package utils

// The shared MIME info cache of freedesktop.org does not exist on Windows

func HaveMimeCache() bool                      { return false }
func MimeTypeFromCache(filename string) string { return "" }
func MimeTypeAliases(mime string) []string     { return nil }
func MimeTypeAncestors(mime string) []string   { return nil }
