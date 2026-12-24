#Usage: Pass your disk index number by using option -disk: .\clean-usb.ps1 -disk <index>
#or pass directly by the first argument: .\clean-usb.ps1 <index>
param([Int32]$disk)

if ($disk -ne 0)
{
	$InputScript = ".\" + $disk + "-input.txt"

	Set-Content $InputScript @"
select disk $($disk)
clean
"@
	$DeviceNotReady = "The device is not ready"
	$RequestNotPerformed = "The request could not be performed"
	$DeviceDoesNotExist = "A device which does not exist was specified"
	$NumberOfRetry=0
	DO
	{
		$Result = diskpart /s $InputScript
		$NumberOfRetry++
		if ($NumberOfRetry -eq 50) #Cannot determine exactly how many times does diskpart need to retry in cases of multiple drives, just to avoid infinity loop
		{
			break
		}
	}
	While (($Result -match $DeviceNotReady) -or ($Result -match $RequestNotPerformed) -or ($Result -match $DeviceDoesNotExist)) #Retry if meet these errors of diskpart.
	Remove-Item $InputScript
	write-host $Result
}
else
{
	write-host "Missing correct disk index number"
}