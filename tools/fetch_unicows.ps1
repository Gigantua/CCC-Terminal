# Downloads what the 32-bit build needs for Windows 95, 98 and Me into obj\unicows\ (once):
#   libunicows.lib  the import library for the Microsoft Layer for Unicode, by Vaclav Slavik (MIT license),
#                   from https://sourceforge.net/projects/libunicows/ (version 1.1.2)
#   unicows.dll     the Microsoft Layer for Unicode 1.1.3790.0, Microsoft's redistributable. Microsoft no longer
#                   hosts it; the Internet Archive keeps the original download (its SHA-1 is the one Microsoft listed).
# Nothing downloaded is run: the zip is unpacked by PowerShell, the cabinet in unicows.exe is cut out and unpacked
# by expand.exe. Every file is checked against a fixed SHA-256.
param([string]$Out = (Join-Path $PSScriptRoot '..\obj\unicows'))
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$lib = Join-Path $Out 'libunicows.lib'
$dll = Join-Path $Out 'unicows.dll'
if ((Test-Path $lib) -and (Test-Path $dll)) { exit 0 }
New-Item -ItemType Directory -Force $Out | Out-Null

function Get-Checked([string]$url, [string]$file, [string]$sha256) {
    if (!(Test-Path $file) -or (Get-FileHash $file -Algorithm SHA256).Hash -ne $sha256) {
        & curl.exe -sSfL -o $file $url  # curl.exe ships with Windows 10 and later; SourceForge serves a web page to Invoke-WebRequest
        if ($LASTEXITCODE) { throw "download of $url failed" }
    }
    $h = (Get-FileHash $file -Algorithm SHA256).Hash
    if ($h -ne $sha256) { throw "$file has SHA-256 $h, expected $sha256" }
}

# libunicows
$zip = Join-Path $Out 'libunicows-1.1.2-msvc6.zip'
Get-Checked 'https://downloads.sourceforge.net/project/libunicows/libunicows/1.1.2/libunicows-1.1.2-msvc6.zip' $zip `
    '35D610586C99E9134E969666AAB5BAC1A27E03AC835328FD4FA9CAE13DF88CF2'
$unz = Join-Path $Out 'libunicows'
Expand-Archive -Force $zip $unz
Copy-Item -Force (Join-Path $unz 'libunicows-1.1.2-msvc6\libunicows.lib') $lib
Copy-Item -Force (Join-Path $unz 'libunicows-1.1.2-msvc6\license.txt') (Join-Path $Out 'libunicows-license.txt')
if ((Get-FileHash $lib -Algorithm SHA256).Hash -ne '6003F1FDFEC62B42923E5802AD9E0AEFDDC700C930EFC1A2A2D75BA1653D8475') { throw "unexpected $lib" }

# unicows.dll: a cabinet inside a self-extracting exe
$exe = Join-Path $Out 'unicows.exe'
Get-Checked 'https://web.archive.org/web/20041210000000id_/https://download.microsoft.com/download/b/7/5/b75eace3-00e2-4aa0-9a6f-0b6882c71642/unicows.exe' $exe `
    '96D46C673E265B0C11EC965C2C4E712EB0E2E3F740C688C2BF206AAD393ADE33'
$b = [IO.File]::ReadAllBytes($exe)
$cab = $null
for ($i = 0; $i -lt $b.Length - 16; $i++) {
    # "MSCF", a zero reserved field, then the cabinet's size
    if ($b[$i] -eq 0x4D -and $b[$i + 1] -eq 0x53 -and $b[$i + 2] -eq 0x43 -and $b[$i + 3] -eq 0x46 -and [BitConverter]::ToInt32($b, $i + 4) -eq 0) {
        $n = [BitConverter]::ToInt32($b, $i + 8)
        if ($n -gt 0 -and $i + $n -le $b.Length) { $cab = $b[$i..($i + $n - 1)]; break }
    }
}
if (!$cab) { throw "no cabinet in $exe" }
$cabFile = Join-Path $Out 'unicows.cab'
[IO.File]::WriteAllBytes($cabFile, [byte[]]$cab)
& expand.exe $cabFile "-F:*" $Out | Out-Null
if ((Get-FileHash $dll -Algorithm SHA256).Hash -ne 'F06F36FA03A5DB4980C9D1120ADA1D9E558515BE73EFF5B7CD34C48C0D9AFD35') { throw "unexpected $dll" }
