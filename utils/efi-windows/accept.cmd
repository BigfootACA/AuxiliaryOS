@echo off
ver > "%~d0\EFIRESULT.TXT"
echo EFI-WINPE-CMD-PASS >> "%~d0\EFIRESULT.TXT"
echo EFI-COMMAND-RUN-%~1 >> "%~d0\EFIRESULT.TXT"
echo EFI-WINPE-CPUS-%NUMBER_OF_PROCESSORS% >> "%~d0\EFIRESULT.TXT"
type "%~d0\EFITEST.ID" >> "%~d0\EFIRESULT.TXT"
if exist "%~d0\ACPIWIN.EXE" (
  "%~d0\ACPIWIN.EXE" %~1
  if errorlevel 1 exit /b 1
  echo EFI-ACPI-DUMP-V1 >> "%~d0\EFIRESULT.TXT"
)
wmic logicaldisk get deviceid,drivetype,volumename > "%~d0\EFIDRIVE.TXT"
for %%d in (C D E F G H I J K L M N O P Q R S T U V W Y Z) do if exist %%d:\bootmgr.efi (
copy /b %%d:\bootmgr.efi NUL > NUL && echo EFI-OPTICAL-NATIVE-PASS %%d: >> "%~d0\EFIRESULT.TXT"
)
echo EFI-WINPE-COMMAND-END >> "%~d0\EFIRESULT.TXT"
type "%~d0\EFIRESULT.TXT"
