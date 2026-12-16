@echo off
rem One click for the interview: starts the dashboard on the real boards with
rem MQTT, records the run, serves these slides and opens them in the browser.
rem Usage: present.bat COM5 COM4   (junction port, car port)
rem        present.bat demo        (rehearsal: fake boards, no hardware)
setlocal
set "SLIDES=%~dp0"
cd /d "%~dp0\.."
set "JPORT=%~1"
set "CPORT=%~2"
if "%JPORT%"=="" set /p JPORT=Junction COM port (e.g. COM5), or demo: 
if /i "%JPORT%"=="demo" (
  start "GLOSA dashboard" python host\server.py --demo
) else (
  if "%CPORT%"=="" set /p CPORT=Car COM port (e.g. COM4): 
  start "GLOSA dashboard" python host\server.py --junction %JPORT% --car %CPORT% --mqtt --record demo-live.jsonl
)
start "GLOSA slides" /min python -m http.server 8795 --bind 127.0.0.1 --directory "%SLIDES%"
timeout /t 4 /nobreak >nul
start "" "http://127.0.0.1:8795/index.html?dash=http://localhost:8000/"
echo Slides and dashboard are running. Close the two windows to stop them.
