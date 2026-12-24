# 마지막 입력 후 지난 시간(초)과 CPU 사용률(%)을 한 줄로 출력한다. 값만 읽고 아무것도 바꾸지 않는다.
Add-Type -TypeDefinition 'using System;using System.Runtime.InteropServices;public class OptiIdle{[StructLayout(LayoutKind.Sequential)]struct L{public uint c;public uint t;}[DllImport("user32.dll")]static extern bool GetLastInputInfo(ref L l);public static uint Sec(){L l=new L();l.c=8;GetLastInputInfo(ref l);return unchecked((uint)Environment.TickCount-l.t)/1000;}}'
$cpu = (Get-Counter '\Processor(_Total)\% Processor Time' -SampleInterval 2 -MaxSamples 1).CounterSamples[0].CookedValue
"$([OptiIdle]::Sec()) $([int]$cpu)"
