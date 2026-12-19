@echo off
rem Builds and runs the GPU watchdog's unit test. Build ccc (Release, x64) first: that makes the shader headers.
setlocal
cd /d "%~dp0.."
for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -property installationPath`) do set VS=%%i
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" > nul || exit /b 1
if not exist obj\tests mkdir obj\tests
cl /nologo /std:c++20 /EHsc /O2 /MT /W3 /D_CRT_SECURE_NO_WARNINGS /DVK_USE_PLATFORM_WIN32_KHR /Iobj\Release /I"%VULKAN_SDK%\Include" ^
   tests\gpu_watchdog.cpp /Foobj\tests\ /Feobj\tests\gpu_watchdog.exe /link user32.lib gdi32.lib shell32.lib advapi32.lib ole32.lib || exit /b 1
obj\tests\gpu_watchdog.exe
