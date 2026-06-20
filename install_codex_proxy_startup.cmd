@echo off
setlocal
powershell -NoProfile -ExecutionPolicy Bypass -Command "$startup=[Environment]::GetFolderPath('Startup'); $shell=New-Object -ComObject WScript.Shell; $shortcut=$shell.CreateShortcut((Join-Path $startup 'CodexQuotaProxy.lnk')); $shortcut.TargetPath='wscript.exe'; $shortcut.Arguments='\"%~dp0start_codex_proxy_hidden.vbs\"'; $shortcut.WorkingDirectory='%~dp0'; $shortcut.Save()"
wscript.exe "%~dp0start_codex_proxy_hidden.vbs"
