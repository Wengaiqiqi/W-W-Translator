@echo off
setlocal
where cl.exe >nul 2>&1
if errorlevel 1 (
    if exist "C:\BuildTools\VC\Auxiliary\Build\vcvars64.bat" (
        call "C:\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul
    )
    where cl.exe >nul 2>&1
    if errorlevel 1 (
        echo [ERROR] Run build.bat in the Visual Studio x64 Native Tools Command Prompt.
        exit /b 1
    )
)

if not exist build mkdir build

rc.exe /nologo /fo build\app.res src\app.rc
if errorlevel 1 (
    echo [ERROR] Application resource build failed.
    exit /b 1
)

echo Building global_transcriber.exe ...
cl.exe /nologo /W4 /O2 /utf-8 /D_CRT_SECURE_NO_WARNINGS /Fobuild\ ^
    src\main.c src\json_util.c src\config.c src\llm_client.c src\clipboard_input.c src\ui_draw.c src\ui_popup.c src\ui_settings.c ^
    build\app.res /Fe:global_transcriber.exe ^
    /link /SUBSYSTEM:WINDOWS user32.lib gdi32.lib shell32.lib comctl32.lib dwmapi.lib winhttp.lib crypt32.lib ole32.lib oleaut32.lib uiautomationcore.lib uuid.lib
if errorlevel 1 (
    echo [ERROR] global_transcriber.exe build failed.
    exit /b 1
)

echo Building test_core.exe ...
cl.exe /nologo /W4 /O2 /utf-8 /D_CRT_SECURE_NO_WARNINGS /Fobuild\ ^
    tests\test_core.c src\json_util.c src\config.c src\llm_client.c src\clipboard_input.c ^
    /Fe:build\test_core.exe ^
    /link /SUBSYSTEM:CONSOLE user32.lib gdi32.lib shell32.lib winhttp.lib crypt32.lib ole32.lib oleaut32.lib uiautomationcore.lib uuid.lib
if errorlevel 1 (
    echo [ERROR] test_core.exe build failed.
    exit /b 1
)

echo Build succeeded.
dir global_transcriber.exe
