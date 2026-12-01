# Sets the operating system and subsystem versions in a 32-bit PE header to 4.0, so Windows 95 loads the program.
# The linker does not accept less than 5.01.
param([Parameter(Mandatory)][string]$Exe)
$ErrorActionPreference = 'Stop'
$b = [IO.File]::ReadAllBytes($Exe)
$pe = [BitConverter]::ToInt32($b, 0x3C)
if ([BitConverter]::ToUInt32($b, $pe) -ne 0x4550) { throw "$Exe is not a PE file" }
$opt = $pe + 24
if ([BitConverter]::ToUInt16($b, $opt) -ne 0x10B) { throw "$Exe is not a 32-bit PE file" }
# MajorOperatingSystemVersion, MinorOperatingSystemVersion, then (after the image version) MajorSubsystemVersion, MinorSubsystemVersion
foreach ($o in 40, 48) {
    $b[$opt + $o] = 4; $b[$opt + $o + 1] = 0
    $b[$opt + $o + 2] = 0; $b[$opt + $o + 3] = 0
}
[IO.File]::WriteAllBytes($Exe, $b)
