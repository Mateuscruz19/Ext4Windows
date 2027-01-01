# Installs 1.3.0, updates it with a new setup and removes it, the way a user
# would. Only for GitHub: it changes the computer it runs on.
#
#   check_installer.ps1 <build folder> <setup.exe>
param([Parameter(Mandatory)] [string] $Build, [Parameter(Mandatory)] [string] $Setup)

$ErrorActionPreference = 'Stop'
if (-not $env:GITHUB_ACTIONS) { throw 'This changes installed programs. It only runs on GitHub.' }
$Build = (Resolve-Path $Build).Path
$Setup = (Resolve-Path $Setup).Path

$folder = Join-Path $env:ProgramFiles 'Ext4Windows'
$app = Join-Path $folder 'ext4windows.exe'
$run = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
$environment = 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager\Environment'
$programs = 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\*'

function Assert([bool] $Condition, [string] $Message) {
    if (-not $Condition) { throw "FAILED: $Message" }
    Write-Host "ok: $Message"
}

# Returns the exit code. Not -Wait: it also waits for programs started from it.
function Invoke-Program([string] $File, [string[]] $Arguments, [int] $Seconds = 120) {
    $process = Start-Process $File -PassThru -ArgumentList $Arguments
    $null = $process.Handle   # without it, ExitCode stays empty
    if (-not $process.WaitForExit($Seconds * 1000)) { throw "$File took too long" }
    return $process.ExitCode
}

function Install([string] $File) {
    Invoke-Program $File '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', '/TASKS=addtopath,autostart'
}

function Wait-For([scriptblock] $Test, [string] $Message) {
    for ($i = 0; $i -lt 100 -and -not (& $Test); $i++) { Start-Sleep -Milliseconds 200 }
    Assert (& $Test) $Message
}

function Get-Installed { @(Get-ItemProperty $programs | Where-Object DisplayName -Like 'Ext4Windows*') }
function Get-PathCount { @((Get-ItemProperty $environment).Path -split ';' | Where-Object { $_ -eq $folder }).Count }
function Test-Server { [bool](Get-Process ext4windows, ext4w -ErrorAction SilentlyContinue) }

$env:EXT4W_KEEP_IMAGES = '1'
& "$Build/tests/test_blockdev.exe" 'partition: read-only never writes to the disk' | Out-Null
$image = (Get-ChildItem $env:TEMP -Filter 'ext4w_*_bd3.img' | Select-Object -First 1).FullName
Assert ([bool]$image) 'there is a test image'

Write-Host '--- 1.3.0, with a drive mounted'
$old = Join-Path $env:RUNNER_TEMP 'old-setup.exe'
Invoke-WebRequest 'https://github.com/Mateuscruz19/Ext4Windows/releases/download/v1.3.0/Ext4Windows-1.3.0-setup.exe' -OutFile $old
Assert ((Get-FileHash $old).Hash -eq '05dccf4da49b8aef40f62f7d108ea9a04ed2077c17ef93c55b2ed853c27310ae') 'the old setup is the published one'
Assert ((Install $old) -eq 0) '1.3.0 installs'
Start-Process $app -ArgumentList 'mount', "`"$image`"", 'Y:', '--ro'
Wait-For { Test-Path 'Y:\' } '1.3.0 mounts a drive'
$before = (Get-FileHash $app).Hash

Write-Host '--- The new setup does not cut off a running program'
Assert ((Install $Setup) -ne 0) 'setup refuses while the app runs'
Assert ((Get-FileHash $app).Hash -eq $before) 'the old app is untouched'
Assert (Test-Path 'Y:\') 'the drive is still mounted'
$null = Invoke-Program $app 'quit'
Wait-For { -not (Test-Server) } 'the old server stopped'

Write-Host '--- Update, on a computer with an old WinFsp that another program uses'
$dll = "${env:ProgramFiles(x86)}\WinFsp\bin\winfsp-x64.dll"
Write-Host "this script uses: $((Get-Process -Id $PID).Modules.FileName -like '*winfsp*')"
# Without the last argument Windows closes the programs that use the library,
# and this script can be one of them
$quiet = '/qn', '/norestart', 'MSIRESTARTMANAGERCONTROL=Disable'
$code = Invoke-Program msiexec.exe (@('/x', "`"$Build\winfsp.msi`"") + $quiet)
Assert ($code -in 0, 3010) "WinFsp is removed ($code)"
$oldWinFsp = Join-Path $env:RUNNER_TEMP 'winfsp-2.0.msi'
Invoke-WebRequest 'https://github.com/winfsp/winfsp/releases/download/v2.0/winfsp-2.0.23075.msi' -OutFile $oldWinFsp
Assert ((Get-AuthenticodeSignature $oldWinFsp).Status -eq 'Valid') 'the old WinFsp is signed'
$code = Invoke-Program msiexec.exe (@('/i', "`"$oldWinFsp`"") + $quiet)
Assert ($code -in 0, 3010) "the old WinFsp installs ($code)"
Assert ((Get-Item $dll).VersionInfo.FileVersion -like '2.0.*') 'it is version 2.0'

$load = "Add-Type -Name N -Namespace W -MemberDefinition '[DllImport(\`"kernel32\`", CharSet=CharSet.Unicode)] public static extern IntPtr LoadLibrary(string p);'; [W.N]::LoadLibrary('$dll'); Start-Sleep 400"
$other = Start-Process powershell.exe -PassThru -ArgumentList '-NoProfile', '-Command', "`"$load`""
Wait-For { (Get-Process -Id $other.Id).Modules.FileName -contains $dll } 'another program uses it'

Assert ((Install $Setup) -eq 0) 'the new setup installs over 1.3.0'
Assert (-not $other.HasExited) 'the other program is still open'
Stop-Process $other
Assert ((Get-Item $dll).VersionInfo.FileVersion -like '2.1.*') 'it updated WinFsp'
$version = (Get-Item "$Build\ext4windows.exe").VersionInfo.ProductVersion
$installed = Get-Installed
Assert ($installed.Count -eq 1) 'Windows lists the app once'
Assert ($installed[0].DisplayVersion -eq $version) "Windows lists version $version"
Assert ((Get-FileHash $app).Hash -eq (Get-FileHash "$Build\ext4windows.exe").Hash) 'the new app is in place'
Assert (-not (Test-Path "$folder\winfsp-x64.dll")) 'the old copy of the library is gone'
Assert ((Get-PathCount) -eq 1) 'the folder is in PATH once'
Assert ((Get-ItemProperty $run).Ext4Windows -eq "`"$app`" --server") 'it starts with Windows'

Write-Host '--- Use the installed app'
$output = & "$folder\ext4w.exe" mount $image Y: 2>&1 | Out-String
Write-Host $output
Assert ($LASTEXITCODE -eq 0 -and (Test-Path 'Y:\')) 'the installed app mounts a drive'
& "$folder\ext4w.exe" quit | Out-Null
Wait-For { -not (Test-Server) } 'the server stopped'

Write-Host '--- The Update button of the app'
# What the user turned off in the app stays off, and the app opens again
Remove-ItemProperty $run Ext4Windows
$arguments = '/SILENT', '/NORESTART', '/NOCLOSEAPPLICATIONS', '/UPDATE=1'
$process = Start-Process $Setup -PassThru -ArgumentList $arguments
$null = $process.Handle
$seen = $false
while (-not $process.WaitForExit(20)) {
    $mutex = $null
    if ([Threading.Mutex]::TryOpenExisting('Local\Ext4WindowsSetup', [ref] $mutex)) { $seen = $true; $mutex.Dispose() }
}
Assert ($process.ExitCode -eq 0) 'the update installs'
Assert $seen 'the setup tells the app that it may close'
Wait-For { (Get-Process ext4windows -ErrorAction SilentlyContinue).MainWindowTitle -contains 'Ext4Windows' } 'the app opens again'
Assert (-not (Get-ItemProperty $run).Ext4Windows) 'it still does not start with Windows'
Assert ((Get-PathCount) -eq 1) 'the folder is still in PATH once'
Get-Process ext4windows | Stop-Process -Force
Wait-For { -not (Test-Server) } 'the app closed'

Write-Host '--- Uninstall'
$uninstall = $installed[0].UninstallString.Trim('"')
$null = Invoke-Program $uninstall '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART'
Wait-For { -not (Test-Path $app) } 'the app is gone'
Wait-For { (Get-Installed).Count -eq 0 } 'Windows no longer lists it'
# The uninstaller does this last
Wait-For { (Get-PathCount) -eq 0 } 'the folder left PATH'
Assert (-not (Get-ItemProperty $run).Ext4Windows) 'it no longer starts with Windows'
Assert (Test-Path $dll) 'WinFsp stays, other programs may use it'
Write-Host 'OK'
