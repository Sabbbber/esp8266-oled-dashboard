@echo off
netsh advfirewall firewall add rule name="Codex Quota Proxy 8099" dir=in action=allow protocol=TCP localport=8099
