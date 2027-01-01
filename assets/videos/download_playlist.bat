@echo off
setlocal
rem Downloads a YouTube playlist as H.264/AAC MP4 files named 1.mp4, 2.mp4, ...
rem Usage: download_playlist.bat "PLAYLIST_URL" SHOW_FOLDER

if "%~2"=="" (
    echo Usage: download_playlist.bat "PLAYLIST_URL" SHOW_FOLDER
    echo Example: download_playlist.bat "https://www.youtube.com/playlist?list=..." murder_drones
    exit /b 1
)
where yt-dlp >nul 2>&1 || (
    echo yt-dlp was not found. Run: winget install yt-dlp.yt-dlp
    echo Then open a new Command Prompt.
    exit /b 1
)

set "OUT=%~dp0downloads\%~2"

yt-dlp --yes-playlist ^
  -f "bv*[vcodec^=avc1][height<=1080][fps<=30]+ba[acodec^=mp4a]" ^
  --merge-output-format mp4 ^
  -o "%OUT%\%%(playlist_index)d.mp4" ^
  --print after_move:"%%(playlist_index)d.mp4 = %%(title)s" ^
  --no-simulate --progress ^
  "%~1"

echo.
echo Files are in: %OUT%
