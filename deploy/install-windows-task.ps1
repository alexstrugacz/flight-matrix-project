#Requires -Version 5.1
#Requires -RunAsAdministrator

[CmdletBinding()]
param(
    [Parameter(Mandatory)]
    [string]$PythonPath,

    [ValidateRange(1, 65535)]
    [int]$Port = 8000,

    [ValidateRange(-90, 90)]
    [double]$Latitude,

    [ValidateRange(-180, 180)]
    [double]$Longitude,

    [ValidateRange(1, 250)]
    [int]$RadiusNm
)

$ErrorActionPreference = 'Stop'
$taskName = 'Flight Matrix API'
$firewallName = 'FlightMatrixApiLocal'
$source = Split-Path -Parent $PSScriptRoot
$install = Join-Path $env:ProgramFiles 'Flight Matrix'
$python = (Get-Item -LiteralPath $PythonPath).FullName

& $python -c 'import sys; sys.exit(sys.version_info < (3, 10))'
if ($LASTEXITCODE -ne 0) {
    throw 'Choose the full path to a machine-wide Python 3.10 or newer interpreter.'
}

$runtimeFiles = @('api/server.py', 'api/flights.py', 'api/swim.py', 'api/weather.py', 'api/radar.py', 'api/upstream.py', 'api/airlines.py', 'assets/airlines.json', 'requirements.txt')
foreach ($file in $runtimeFiles) {
    if (-not (Test-Path -LiteralPath (Join-Path $source $file) -PathType Leaf)) {
        throw "Missing $file. Extract the complete Flight Matrix bundle before running setup."
    }
}

$existingTask = Get-ScheduledTask -TaskName $taskName -TaskPath '\' -ErrorAction SilentlyContinue
if ($existingTask.State -eq 'Running') {
    Stop-ScheduledTask -TaskName $taskName -TaskPath '\'
}

# Install only the API and artwork. The firmware and its Wi-Fi header stay on the development computer.
New-Item -ItemType Directory -Force -Path (Join-Path $install 'api'), (Join-Path $install 'assets') | Out-Null
foreach ($file in $runtimeFiles) {
    Copy-Item -LiteralPath (Join-Path $source $file) -Destination (Join-Path $install $file) -Force
}

& $python -m pip --disable-pip-version-check install --upgrade --target (Join-Path $install 'api') -r (Join-Path $install 'requirements.txt')
if ($LASTEXITCODE -ne 0) {
    Write-Warning 'Could not install Pillow. Flight tracking and forecasts still work independently of weather radar.'
}

$serverScript = Join-Path $install 'api/server.py'
$arguments = '-B -u "{0}" --live --host 0.0.0.0 --port {1}' -f $serverScript, $Port
$culture = [System.Globalization.CultureInfo]::InvariantCulture
if ($PSBoundParameters.ContainsKey('Latitude')) {
    $arguments += ' --lat ' + $Latitude.ToString($culture)
}
if ($PSBoundParameters.ContainsKey('Longitude')) {
    $arguments += ' --lon ' + $Longitude.ToString($culture)
}
if ($PSBoundParameters.ContainsKey('RadiusNm')) {
    $arguments += " --radius-nm $RadiusNm"
}

$action = New-ScheduledTaskAction -Execute $python -Argument $arguments -WorkingDirectory $install
$trigger = New-ScheduledTaskTrigger -AtStartup
$trigger.Delay = 'PT30S'
$principal = New-ScheduledTaskPrincipal -UserId 'LOCALSERVICE' -LogonType ServiceAccount -RunLevel Limited
$settings = New-ScheduledTaskSettingsSet -ExecutionTimeLimit ([TimeSpan]::Zero) `
    -RestartCount 5 -RestartInterval (New-TimeSpan -Minutes 1) -MultipleInstances IgnoreNew
Register-ScheduledTask -TaskName $taskName -TaskPath '\' -Action $action -Trigger $trigger `
    -Principal $principal -Settings $settings -Force | Out-Null

$firewall = @{
    Name = $firewallName
    Enabled = 'True'
    Direction = 'Inbound'
    Action = 'Allow'
    Profile = 'Private'
    Protocol = 'TCP'
    Program = $python
    LocalPort = "$Port"
    RemoteAddress = 'LocalSubnet'
}
if (Get-NetFirewallRule -Name $firewallName -ErrorAction SilentlyContinue) {
    Set-NetFirewallRule @firewall | Out-Null
} else {
    New-NetFirewallRule @firewall -DisplayName 'Flight Matrix API (local network)' | Out-Null
}

Start-ScheduledTask -TaskName $taskName -TaskPath '\'
$ready = $false
$probe = "http://127.0.0.1:$Port/api/airline-icons/UAL.rgb565"
for ($attempt = 0; $attempt -lt 15; $attempt++) {
    try {
        $response = Invoke-WebRequest -Uri $probe -UseBasicParsing -TimeoutSec 2
        if ($response.RawContentLength -eq 1152) {
            $ready = $true
            break
        }
    } catch {
        # The task may still be starting.
    }
    Start-Sleep -Seconds 1
}
if (-not $ready) {
    $taskInfo = Get-ScheduledTaskInfo -TaskName $taskName -TaskPath '\'
    throw "The task was installed but the API did not respond on port $Port. LastTaskResult: $($taskInfo.LastTaskResult). Check that Local Service can run Python and that the port is free."
}

Write-Host "Flight Matrix API is running on port $Port and is scheduled to start at boot."
Write-Host 'Use the IPv4 address of this PC on the same private network as the ESP32:'
Get-NetIPConfiguration | Where-Object IPv4DefaultGateway | ForEach-Object {
    foreach ($address in $_.IPv4Address.IPAddress) {
        Write-Host "  http://$($address):$Port/api/current-flight"
    }
}
