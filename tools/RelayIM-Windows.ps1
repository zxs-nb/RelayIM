param(
    [Parameter(Mandatory=$true)]
    [ValidatePattern('^[a-zA-Z0-9_][a-zA-Z0-9@._-]*$')]
    [string]$SshHost,
    [Parameter(Mandatory=$true)]
    [ValidatePattern('^/[a-zA-Z0-9_./-]+$')]
    [string]$ProjectPath,
    [ValidateSet('run','resume')]
    [string]$Action='run'
)
$ErrorActionPreference = 'Stop'
$code = 2
try {
    $remote = "cd '$ProjectPath' && python3 tools/relay.py $Action"
    & ssh -o ServerAliveInterval=30 $SshHost $remote
    $code = $LASTEXITCODE
} catch {
    Write-Warning $_.Exception.Message
}
if ($code -eq 0) {
    $message = 'Review passed. Please run your manual tests. See docs/testing and relay.py status.'
} elseif ($code -eq 255) {
    $message = 'SSH interrupted. Check relay.py status on Ubuntu before retrying.'
} else {
    $message = 'Automation paused. Check terminal output and relay.py status on Ubuntu.'
}
Write-Host $message
try {
    Add-Type -AssemblyName System.Windows.Forms
    [void][System.Windows.Forms.MessageBox]::Show($message, 'RelayIM')
} catch {
    Write-Warning 'Windows notification unavailable. See console.'
}
exit $code
