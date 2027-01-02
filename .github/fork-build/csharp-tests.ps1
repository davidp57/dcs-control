#Requires -Version 7
# Runs the built C# tests on a hosted runner (fork-build.yml) as a standard user, and compares the failures with
# expected-failures.txt beside this script. A runner's own account is an administrator, and there DCS Control refuses to
# launch DCS, as it should: about 20 tests failed for that alone.
# Exit 1: a test failed that is not in the list, or the run has no result.
param([string]$User = 'fork-build-tests')
$ErrorActionPreference = 'Stop'
if ($env:GITHUB_ACTIONS -ne 'true') { throw 'For a hosted runner only: it makes a Windows user and opens this folder to it.' }
$root = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$program = Join-Path $root 'tests/DcsVr.Tests/bin/Release/net10.0-windows/DcsVr.Tests.exe'
if (-not (Test-Path -LiteralPath $program)) { throw "$program is not built." }

# The password lives as long as this process; the runner is thrown away after the job.
# net.exe, not New-LocalUser: that module does not load in every PowerShell 7.
$secret = 'Aa1!' + [Convert]::ToHexString([Security.Cryptography.RandomNumberGenerator]::GetBytes(5))
& net user $User $secret /add | Out-Null  # a member of Users, no more
if ($LASTEXITCODE -ne 0) { throw 'The test user was not made.' }
$password = ConvertTo-SecureString -AsPlainText -Force $secret
& icacls $root /grant "${User}:(OI)(CI)M" /T /C /Q | Out-Null
if ($LASTEXITCODE -ne 0) { throw 'The test user gets no access to the checkout.' }

$results = Join-Path $root 'artifacts/tests'
New-Item -ItemType Directory -Path $results -Force | Out-Null
$failedList = Join-Path $results 'last-failed.txt'
Remove-Item -LiteralPath $failedList -Force -ErrorAction SilentlyContinue
$log = Join-Path $results 'run.log'
# Start-Process hands on this account's environment: these would name the administrator's folders. Windows makes the new
# user's with the profile it loads.
$userFolder = Join-Path (Split-Path -Parent $env:USERPROFILE) $User
$environment = @{
    USERNAME = $User; USERPROFILE = $userFolder; HOMEPATH = $userFolder.Substring(2)
    APPDATA = "$userFolder\AppData\Roaming"; LOCALAPPDATA = "$userFolder\AppData\Local"; TEMP = "$userFolder\AppData\Local\Temp"; TMP = "$userFolder\AppData\Local\Temp"
}
$run = Start-Process -Environment $environment -FilePath $program -ArgumentList "`"$root`"" -WorkingDirectory $root -LoadUserProfile -PassThru -Wait `
    -Credential ([pscredential]::new($User, $password)) -RedirectStandardOutput $log -RedirectStandardError "$log.err"
Get-Content -LiteralPath $log, "$log.err"
if (-not (Test-Path -LiteralPath $failedList)) { throw "The tests ended without a result (exit $($run.ExitCode))." }

$failed = @(Get-Content -LiteralPath $failedList | Where-Object { $_ })
if ($run.ExitCode -ne 0 -and -not $failed.Count) { throw "The tests ended with exit $($run.ExitCode) and named no failure." }
$expected = @(Get-Content -LiteralPath (Join-Path $PSScriptRoot 'expected-failures.txt') | Where-Object { $_ -and $_ -notlike '#*' })
$new = @($failed | Where-Object { $_ -cnotin $expected })
foreach ($name in $expected) {
    if ($name -cin $failed) { Write-Host "Expected on a runner: FAIL $name" } else { Write-Host "::warning::Passes now, take it out of expected-failures.txt: $name" }
}
foreach ($name in $new) { Write-Host "::error::FAIL $name" }
Write-Host "$($failed.Count) failed, $($new.Count) of them not expected."
exit ($new.Count ? 1 : 0)
