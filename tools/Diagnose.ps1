[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [ValidatePattern('^COM[1-9][0-9]*$')]
    [string] $Port,
    [ValidateSet('info', 'selftest', 'listen', 'probe', 'scan', 'vin', 'dtc', 'live', 'vag', 'vaglive',
        'vagmodules', 'vagengine', 'vaggateway', 'vagcluster', 'vagabs', 'vagairbag',
        'vagtransmission', 'vagclimate', 'vagelectrics', 'vagcolumn', 'vagsteering', 'vagradio',
        'vagdriverdoor', 'vagrearleftdoor', 'help')]
    [string[]] $Command = @('info', 'scan')
)

$ErrorActionPreference = 'Stop'
$serial = [System.IO.Ports.SerialPort]::new(
    $Port, 115200, [System.IO.Ports.Parity]::None, 8, [System.IO.Ports.StopBits]::One
)
$serial.NewLine = [string][char]10
$serial.ReadTimeout = 250
$serial.WriteTimeout = 1000
$serial.DtrEnable = $true
try {
    $serial.Open()
    Start-Sleep -Milliseconds 150
    $serial.DiscardInBuffer()
    foreach ($item in $Command) {
        $commandName = $item.ToLowerInvariant()
        $serial.Write($commandName + $serial.NewLine)
        $timer = [System.Diagnostics.Stopwatch]::StartNew()
        $done = $false
        while ($timer.ElapsedMilliseconds -lt 65000) {
            try {
                $line = $serial.ReadLine().TrimEnd([char]13)
            } catch [System.TimeoutException] {
                continue
            }
            if ($line -ceq "END $commandName") {
                $done = $true
                break
            }
            if ($line -cne 'END boot') { Write-Output $line }
        }
        if (-not $done) { throw "No complete '$commandName' response from the Nucleo on $Port." }
    }
} finally {
    $serial.Dispose()
}
