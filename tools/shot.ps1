# Opens two files in a portable Notepad++, runs FasterCompare menu commands and saves a picture after each.
param([Parameter(Mandatory)][string]$Npp, [Parameter(Mandatory)][string]$A, [Parameter(Mandatory)][string]$B,
	[Parameter(Mandatory)][string]$Out, [string[]]$Commands = @('Compare'), [string]$Plugin = 'FasterCompare')
Add-Type -ReferencedAssemblies System.Drawing @"
using System; using System.Text; using System.Drawing; using System.Runtime.InteropServices;
public static class W {
 [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
 [DllImport("user32.dll")] static extern IntPtr GetMenu(IntPtr h);
 [DllImport("user32.dll")] static extern int GetMenuItemCount(IntPtr m);
 [DllImport("user32.dll")] static extern IntPtr GetSubMenu(IntPtr m,int i);
 [DllImport("user32.dll")] static extern uint GetMenuItemID(IntPtr m,int i);
 [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern int GetMenuStringW(IntPtr m,uint i,StringBuilder s,int n,uint f);
 [DllImport("user32.dll")] public static extern IntPtr SendMessageW(IntPtr h,uint m,IntPtr w,IntPtr l);
 [DllImport("user32.dll")] static extern bool SetWindowPos(IntPtr h,IntPtr a,int x,int y,int w,int t,uint f);
 [DllImport("user32.dll")] static extern bool ShowWindow(IntPtr h,int c);
 [DllImport("user32.dll")] static extern bool PrintWindow(IntPtr h,IntPtr dc,uint f);
 static uint Find(IntPtr m,string plugin,string text,bool inside){
  for(int i=0;i<GetMenuItemCount(m);i++){ var s=new StringBuilder(256); GetMenuStringW(m,(uint)i,s,256,0x400); var t=s.ToString().Split('\t')[0];
   var sub=GetSubMenu(m,i); if(sub!=IntPtr.Zero){ uint r=Find(sub,plugin,text,inside||t==plugin); if(r!=0)return r; } else if(inside&&t==text) return GetMenuItemID(m,i);} return 0; }
 public static bool Run(IntPtr h,string plugin,string text){ uint id=Find(GetMenu(h),plugin,text,false); if(id==0)return false; SendMessageW(h,0x111,(IntPtr)id,IntPtr.Zero); return true; }
 [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern IntPtr FindWindowExW(IntPtr p,IntPtr a,string c,string t);
 [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
 public static string Carets(IntPtr h){ string r=""; IntPtr c=IntPtr.Zero; while((c=FindWindowExW(h,c,"Scintilla",null))!=IntPtr.Zero) if(IsWindowVisible(c)){
  long a=(long)SendMessageW(c,2009,IntPtr.Zero,IntPtr.Zero), p=(long)SendMessageW(c,2008,IntPtr.Zero,IntPtr.Zero); r+=" [anchor "+a+" caret "+p+" line "+((long)SendMessageW(c,2166,(IntPtr)p,IntPtr.Zero)+1)+" top "+SendMessageW(c,2152,IntPtr.Zero,IntPtr.Zero)+"]"; } return r; }
 [DllImport("user32.dll")] static extern bool PostMessageW(IntPtr h,uint m,IntPtr w,IntPtr l);
 [DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr h,int id);
 [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h,out uint p);
 [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h,out Rectangle r);
 public static bool Post(IntPtr h,string plugin,string text){ uint id=Find(GetMenu(h),plugin,text,false); return id!=0&&PostMessageW(h,0x111,(IntPtr)id,IntPtr.Zero); }
 public static IntPtr Dialog(int pid){ IntPtr d=IntPtr.Zero; while((d=FindWindowExW(IntPtr.Zero,d,"#32770",null))!=IntPtr.Zero){ uint p; GetWindowThreadProcessId(d,out p); if(p==pid&&IsWindowVisible(d))return d; } return IntPtr.Zero; }
 public static void Click(IntPtr d,int id){ SendMessageW(GetDlgItem(d,id),0xF5,IntPtr.Zero,IntPtr.Zero); }
 public static void ShotDialog(IntPtr d,string file){ Rectangle r; GetWindowRect(d,out r); Shot(d,r.Width-r.X,r.Height-r.Y,file); }
 public static void Size(IntPtr h,int w,int t){ ShowWindow(h,4); SetWindowPos(h,(IntPtr)1,40,40,w,t,0x10); }
 public static void Shot(IntPtr h,int w,int t,string file){ using(var b=new Bitmap(w,t)) { using(var g=Graphics.FromImage(b)){ var dc=g.GetHdc(); PrintWindow(h,dc,2); g.ReleaseHdc(dc);} b.Save(file);} }
}
"@
[void][W]::SetProcessDPIAware() # real pixels, so pictures are not cut off on a scaled display
$p = Start-Process $Npp -PassThru -ArgumentList '-multiInst','-nosession',"`"$A`"","`"$B`""
try {
	for ($i = 0; $i -lt 50 -and -not $p.MainWindowHandle; $i++) { Start-Sleep -Milliseconds 100; $p.Refresh() }
	Start-Sleep -Milliseconds 700
	$h = $p.MainWindowHandle; [W]::Size($h, 1900, 1000)
	$n = 0
	foreach ($c in ($Commands -split ',')) {
		if ($c -match "^(.+\.\.\.)(?::(.+))?$") { # opens a dialog: picture it, then click the controls given after the colon
			$name, $clicks = $Matches[1], $Matches[2]; $n++
			$ok = [W]::Post($h, $Plugin, $name); Start-Sleep -Milliseconds 700
			$d = [W]::Dialog($p.Id)
			foreach ($id in ($clicks -split "\+" | Where-Object { $_ })) { if ($id -in "1", "2") { [W]::ShotDialog($d, "$Out$n.png") }; [W]::Click($d, [int]$id) }
			Start-Sleep -Milliseconds 700
			"$n '$c' sent: $ok, dialog found: $($d -ne 0), still open: $([W]::Dialog($p.Id) -eq $d), alive: $(-not $p.HasExited)"
			continue
		}
		$ok = [W]::Run($h, $Plugin, $c); Start-Sleep -Milliseconds 500; $n++
		[W]::Shot($h, 1900, 1000, "$Out$n.png"); "$n '$c' sent: $ok, alive: $(-not $p.HasExited)$([W]::Carets($h))"
	}
} finally { if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force } }
