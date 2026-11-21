@echo off
rem Builds BasiliskModes.exe with the MSVC Build Tools (static CRT, size-optimised).
setlocal
cd /d "%~dp0"
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
cl /nologo /O1 /Os /GS- /Gy /MT /W3 /D_CRT_SECURE_NO_WARNINGS main.c /Fe:BasiliskModes.exe /link /SUBSYSTEM:WINDOWS /OPT:REF /OPT:ICF /MANIFEST:EMBED /MANIFESTINPUT:app.manifest || exit /b 1
del main.obj 2>nul
echo Built BasiliskModes.exe
