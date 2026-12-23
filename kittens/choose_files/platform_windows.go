package choose_files

// The longest file name in UTF-8 that NTFS allows, 255 UTF-16 units
const name_max = 255 * 3

// Windows has no FIFOs in the file system
const o_nonblock = 0
