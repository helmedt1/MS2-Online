@echo off
rem Build MS2OnlineNative.dll (MSVC from VS 2026). Output: build\MS2OnlineNative.dll
rem   build.cmd       - DLL (Dumper-7 SDK objects are compiled once into build\sdk; delete it after a new dump)
rem   build.cmd test  - net core test without the game: build\NetTest.exe (and runs it)
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul
where cl >nul 2>nul || (echo cl.exe not found & exit /b 1)
cd /d "%~dp0"
if not exist build\sdk mkdir build\sdk
set FLAGS=/nologo /O2 /MT /EHsc /std:c++20 /utf-8 /W3 /DNOMINMAX /D_CRT_SECURE_NO_WARNINGS
set NET=Log.cpp Config.cpp net\NetAddress.cpp net\UdpTransport.cpp net\SimTransport.cpp net\Session.cpp

if /i "%1"=="test" (
    cl %FLAGS% /Fobuild\ tests\NetTest.cpp %NET% /Fe:build\NetTest.exe /link ws2_32.lib || exit /b 1
    build\NetTest.exe
    exit /b
)

set MH=C:\Users\user\source\repos\DS2TextChat\MinHook_134
set STEAM=E:\Tools\Steamworks SDK
set SDK=%~dp0..\..\dump\Dumper-7\5.6.1\CppSDK\SDK
if not exist "%SDK%\Basic.hpp" (echo Dumper-7 SDK not found: %SDK% & exit /b 1)

if not exist build\sdk\Engine_functions.obj (
    echo Compiling Dumper-7 SDK, takes a few minutes...
    cl %FLAGS:/W3=/w% /c /bigobj /Fobuild\sdk\ "%SDK%\Basic.cpp" "%SDK%\CoreUObject_functions.cpp" "%SDK%\Engine_functions.cpp" || exit /b 1
)

cl %FLAGS% /LD /I"%MH%\include" /I"%MH%\src" /I"%STEAM%\public" /I"%SDK%" /Fobuild\ ^
   dllmain.cpp game\Game.cpp game\Puppet.cpp game\Unreal.cpp game\Enemies.cpp game\Allies.cpp game\Lifts.cpp game\Effects.cpp game\Hits.cpp game\AutoTest.cpp net\SteamTransport.cpp net\SteamLobby.cpp net\DiscordPresence.cpp %NET% ^
   "%MH%\src\buffer.c" "%MH%\src\hook.c" "%MH%\src\trampoline.c" "%MH%\src\hde\hde64.c" ^
   build\sdk\Basic.obj build\sdk\CoreUObject_functions.obj build\sdk\Engine_functions.obj ^
   /Fe:build\MS2OnlineNative.dll ^
   /link /DLL kernel32.lib user32.lib ws2_32.lib "%STEAM%\redistributable_bin\win64\steam_api64.lib" ^
   delayimp.lib /DELAYLOAD:steam_api64.dll /MAP:build\MS2OnlineNative.map || exit /b 1
