# kitty shell integration for PowerShell, both Windows PowerShell 5.1 and
# PowerShell 7. kitty loads it into the PowerShell it starts, unless it is
# started with a command or a script, with:
#   powershell -NoExit -Command ". 'path\to\kitty.ps1'"
# To load it by hand, add this to your profile:
#   if ($env:KITTY_INSTALLATION_DIR) { . "$env:KITTY_INSTALLATION_DIR\shell-integration\powershell\kitty.ps1" }

if ($Global:__ksi_loaded) { return }
if (-not $env:KITTY_SHELL_INTEGRATION) {
    if (-not $env:KITTY_WINDOW_ID) { return }  # not running in kitty
    $env:KITTY_SHELL_INTEGRATION = 'enabled'  # loaded by hand
}
$Global:__ksi_loaded = $true
$Global:__ksi_opts = " $env:KITTY_SHELL_INTEGRATION "
# Not inherited by shells run from this one, which are not run by kitty
Remove-Item Env:\KITTY_SHELL_INTEGRATION -ErrorAction SilentlyContinue

function Global:__ksi_wants([string]$feature) {
    return -not $Global:__ksi_opts.Contains(" no-$feature ")
}

$Global:__ksi_esc = [string][char]27
$Global:__ksi_st = "$([char]27)\"
$Global:__ksi_original_prompt = $function:prompt
$Global:__ksi_command_entered = $false

function Global:__ksi_remove_control_chars([string]$s) {
    return $s -replace '[\x00-\x1f\x7f]', ' '
}

function Global:prompt {
    # These must be saved first, before anything changes them
    $succeeded = $?
    $exit_code = $Global:LASTEXITCODE
    $e = $Global:__ksi_esc
    $st = $Global:__ksi_st
    $out = ''
    if (__ksi_wants 'prompt-mark') {
        if ($Global:__ksi_command_entered) {
            # The exit code of the last program is only known when it failed
            $status = 0
            if (-not $succeeded) { $status = if ($exit_code -is [int] -and $exit_code -ne 0) { $exit_code } else { 1 } }
            $out += "$e]133;D;$status$st"
        }
        $out += "$e]133;A$st"
    }
    $Global:__ksi_command_entered = $false
    $loc = $ExecutionContext.SessionState.Path.CurrentLocation
    if ($loc.Provider.Name -eq 'FileSystem') {
        if (__ksi_wants 'cwd') {
            # Only the location of PowerShell changes, not its current directory
            $out += "$e]9;9;`"$($loc.ProviderPath)`"$st"
        }
    }
    if (__ksi_wants 'title') {
        $title = "$loc"
        if ($HOME -and ($title -eq $HOME -or $title.StartsWith("$HOME\"))) { $title = '~' + $title.Substring($HOME.Length) }
        $out += "$e]2;$(__ksi_remove_control_chars $title)$st"
    }
    if (__ksi_wants 'cursor') { $out += "$e[5 q" }  # a blinking beam at the prompt
    $Global:LASTEXITCODE = $exit_code
    if ($Global:__ksi_original_prompt) { $out += & $Global:__ksi_original_prompt } else { $out += "PS $loc> " }
    if (__ksi_wants 'prompt-mark') { $out += "$e]133;B$st" }
    $Global:LASTEXITCODE = $exit_code
    return $out
}

# The start of the output of commands is marked when Enter accepts them
if ((Get-Module PSReadLine) -and ((__ksi_wants 'prompt-mark') -or (__ksi_wants 'title') -or (__ksi_wants 'cursor'))) {
    # PSReadLine 2.0, of Windows PowerShell 5.1, has no -Chord
    $handler = Get-PSReadLineKeyHandler -Bound -ErrorAction SilentlyContinue | Where-Object { $_.Key -eq 'Enter' } | Select-Object -First 1
    $Global:__ksi_accept = if ($handler) { $handler.Function } else { 'AcceptLine' }
    # Only the default handlers, others are left alone
    if ($Global:__ksi_accept -in @('AcceptLine', 'ValidateAndAcceptLine')) {
        Set-PSReadLineKeyHandler -Chord Enter -BriefDescription 'kitty' -Description 'Accept the line and tell kitty a command started' -ScriptBlock {
            $line = $null
            $cursor = $null
            [Microsoft.PowerShell.PSConsoleReadLine]::GetBufferState([ref]$line, [ref]$cursor)
            if ($Global:__ksi_accept -eq 'ValidateAndAcceptLine') { [Microsoft.PowerShell.PSConsoleReadLine]::ValidateAndAcceptLine() }
            else { [Microsoft.PowerShell.PSConsoleReadLine]::AcceptLine() }
            $e = $Global:__ksi_esc
            $st = $Global:__ksi_st
            $out = ''
            if (__ksi_wants 'cursor') { $out += "$e[0 q" }
            if ($line.Trim() -and (__ksi_wants 'title')) { $out += "$e]2;$(__ksi_remove_control_chars $line)$st" }
            if (__ksi_wants 'prompt-mark') {
                # EscapeDataString() of .NET Framework fails for long strings
                if ($line.Length -gt 8192) { $line = $line.Substring(0, 8192) }
                $out += "$e]133;C;cmdline_url=$([uri]::EscapeDataString($line))$st"
            }
            [Console]::Write($out)
            $Global:__ksi_command_entered = $true
        }
    }
    Remove-Variable handler -ErrorAction SilentlyContinue
}

if ($env:KITTY_SI_RUN_COMMAND_AT_STARTUP) {
    $__ksi_cmd = $env:KITTY_SI_RUN_COMMAND_AT_STARTUP
    Remove-Item Env:\KITTY_SI_RUN_COMMAND_AT_STARTUP
    Invoke-Expression $__ksi_cmd
    Remove-Variable __ksi_cmd
}
