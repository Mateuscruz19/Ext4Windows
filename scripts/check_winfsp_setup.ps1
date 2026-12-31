# Removes WinFsp from the computer and lets ext4w.exe install it again, the way
# a new user would. Only for GitHub: it changes the computer it runs on.
#
#   check_winfsp_setup.ps1 <build folder>
param([Parameter(Mandatory)] [string] $Build)

$ErrorActionPreference = 'Stop'
if (-not $env:GITHUB_ACTIONS) { throw 'This removes WinFsp. It only runs on GitHub.' }
$Build = (Resolve-Path $Build).Path   # msiexec refuses forward slashes

$app = Join-Path (New-Item -ItemType Directory (Join-Path $env:RUNNER_TEMP 'one-file')) 'ext4w.exe'
Copy-Item "$Build/ext4w.exe" $app   # nothing else in that folder

# An image with a file system in it, left behind by a test
$env:EXT4W_KEEP_IMAGES = '1'
& "$Build/tests/test_blockdev.exe" 'partition: read-only never writes to the disk' | Out-Null
$image = (Get-ChildItem $env:TEMP -Filter 'ext4w_*_bd3.img' | Select-Object -First 1).FullName
if (-not $image) { throw 'No test image' }

function Invoke-App([int] $Code, [string] $Text, [string[]] $Arguments) {
    # Windows PowerShell and pwsh stop on stderr output when it is an error
    $ErrorActionPreference = 'Continue'
    $output = (& $app @Arguments 2>&1 | Out-String).Trim()
    Write-Host "> ext4w $Arguments`n$output"
    if ($LASTEXITCODE -ne $Code -or -not $output.Contains($Text)) {
        throw "Expected exit code $Code and '$Text', got exit code $LASTEXITCODE"
    }
}

$key = 'HKLM:\SOFTWARE\WOW6432Node\WinFsp'
$dll = Join-Path (Get-ItemProperty $key).InstallDir 'bin\winfsp-x64.dll'
$copy = New-Item -ItemType Directory (Join-Path $env:RUNNER_TEMP 'only-library\bin')
Copy-Item $dll $copy

Write-Host '--- Remove WinFsp'
# Without the last argument Windows closes the programs that use the library,
# and this script can be one of them
$remove = Start-Process msiexec.exe -PassThru -ArgumentList '/x', "`"$Build\winfsp.msi`"", '/qn', '/norestart', 'MSIRESTARTMANAGERCONTROL=Disable'
$null = $remove.Handle   # without it, ExitCode stays empty
if (-not $remove.WaitForExit(120000)) { throw 'Removing WinFsp took too long' }
if ($remove.ExitCode -notin 0, 3010) { throw "Could not remove WinFsp: $($remove.ExitCode)" }
if (Test-Path $dll) { throw 'WinFsp is still there' }
Invoke-App 1 'is missing or too old' 'mount', $image, 'Y:'

Write-Host '--- The library without its driver'
New-Item $key -Force | Out-Null
Set-ItemProperty $key InstallDir ($copy.Parent.FullName + '\')
Invoke-App 1 'is missing or too old' 'mount', $image, 'Y:'
Invoke-App 0 '' 'quit'   # it holds the library
Remove-Item $key -Recurse

Write-Host '--- Install it with the app'
Invoke-App 1 'is missing or too old' 'mount', $image, 'Y:'
Invoke-App 0 'WinFsp is installed' 'install-winfsp'
Invoke-App 0 'Mounted' 'mount', $image, 'Y:'
if (-not (Test-Path 'Y:\')) { throw 'The drive is not there' }
Invoke-App 0 'Unmounted' 'unmount', 'Y:'
Invoke-App 0 '' 'quit'
Write-Host 'OK'
