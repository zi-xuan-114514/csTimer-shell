Add-Type @"
using System;using System.Text;using System.Runtime.InteropServices;
public class BK {
 [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc cb, IntPtr l);
 delegate bool EnumProc(IntPtr h, IntPtr l);
 [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern int GetClassNameW(IntPtr h, StringBuilder s, int n);
 [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
 [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint p);
 [DllImport("user32.dll")] public static extern bool PostMessageW(IntPtr h,uint m,IntPtr w,IntPtr l);
 public struct RECT{public int l,t,r,b;}
 public static IntPtr Find(uint pid,string cls){
   IntPtr res=IntPtr.Zero;
   EnumWindows((h,l)=>{ uint p=0; GetWindowThreadProcessId(h,out p);
     if(p==pid){ var sb=new StringBuilder(256); GetClassNameW(h,sb,256); if(sb.ToString()==cls) res=h; }
     return true;},IntPtr.Zero);
   return res;
 }
}
"@
Add-Type -AssemblyName System.Drawing

function Shot($name) {
  $h=[BK]::Find([uint32](Get-Process csTimerShell).Id,'CsTimerBallWindow')
  $r=New-Object BK+RECT; [BK]::GetWindowRect($h,[ref]$r)|Out-Null
  $w=[int]($r.r-$r.l); $ht=[int]($r.b-$r.t)
  $bmp=New-Object Drawing.Bitmap $w,$ht
  $g=[Drawing.Graphics]::FromImage($bmp)
  $g.CopyFromScreen($r.l,$r.t,0,0,(New-Object Drawing.Size $w,$ht))
  $bmp.Save("F:\cstimer-shell\$name",[Drawing.Imaging.ImageFormat]::Png)
  Write-Output "$name  rect=$($r.l),$($r.t) size=${w}x${ht}"
}

function Click($fx,$fy) {
  $h=[BK]::Find([uint32](Get-Process csTimerShell).Id,'CsTimerBallWindow')
  $r=New-Object BK+RECT; [BK]::GetWindowRect($h,[ref]$r)|Out-Null
  $w=[int]($r.r-$r.l); $ht=[int]($r.b-$r.t)
  $x=[int]($w*$fx); $y=[int]($ht*$fy)
  $l=[IntPtr](($y -shl 16) -bor ($x -band 0xFFFF))
  [BK]::PostMessageW($h,0x0201,[IntPtr]::Zero,$l)|Out-Null
  Start-Sleep -Milliseconds 120
  [BK]::PostMessageW($h,0x0202,[IntPtr]::Zero,$l)|Out-Null
}
