@echo off
set T=%TEMP%\ccc_tp
if exist "%T%" rd /s /q "%T%"
md "%T%"
copy /y "%SystemRoot%\System32\chcp.com" "%T%\probe.com" > nul
copy /y "%SystemRoot%\System32\rundll32.exe" "%T%\guiprobe.exe" > nul
> "%T%\probe.bat" echo @echo probe.bat ran
> "%T%\Mixed.Bat" echo @echo Mixed.Bat ran
set PATH=%T%;%PATH%

echo [1 .COM through PATH, before the .BAT of the same name]
probe
echo errorlevel=%errorlevel%
echo [2 upper case name]
PROBE
echo [3 PATHEXT puts .BAT first]
set PATHEXT=.BAT;.COM;.EXE
call probe
set PATHEXT=.COM;.EXE;.BAT;.CMD
echo [4 mixed case extension on disk]
call mixed
echo [5 explicit extension in another case]
probe.COM
echo [6 GUI program through PATH]
guiprobe
echo errorlevel=%errorlevel%
echo [7 GUI program with its extension, upper case]
GUIPROBE.EXE
echo errorlevel=%errorlevel%
echo [8 system program through the original PATH]
chcp > nul
echo errorlevel=%errorlevel%
echo [9 not found]
ccc_no_such_program 2>&1
echo errorlevel=%errorlevel%
rd /s /q "%T%"
echo done
