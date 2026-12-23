# Opens two files in a portable Notepad++, runs FasterCompare menu commands and saves a picture after each.
param([Parameter(Mandatory)][string]$Npp, [Parameter(Mandatory)][string]$A, [Parameter(Mandatory)][string]$B,
	[Parameter(Mandatory)][string]$Out, [string[]]$Commands = @('Compare'))
Add-Type -ReferencedAssemblies System.Drawing @"
using System; using System.Text; using System.Drawing; using System.Runtime.InteropServices;
public static class W {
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
 public static void Size(IntPtr h,int w,int t){ ShowWindow(h,4); SetWindowPos(h,(IntPtr)1,40,40,w,t,0x10); }
 public static void Shot(IntPtr h,int w,int t,string file){ using(var b=new Bitmap(w,t)) { using(var g=Graphics.FromImage(b)){ var dc=g.GetHdc(); PrintWindow(h,dc,2); g.ReleaseHdc(dc);} b.Save(file);} }
}
"@
$p = Start-Process $Npp -PassThru -ArgumentList '-multiInst','-nosession',"`"$A`"","`"$B`""
try {
	for ($i = 0; $i -lt 50 -and -not $p.MainWindowHandle; $i++) { Start-Sleep -Milliseconds 100; $p.Refresh() }
	Start-Sleep -Milliseconds 700
	$h = $p.MainWindowHandle; [W]::Size($h, 1300, 720)
	$n = 0
	foreach ($c in ($Commands -split ',')) {
		$ok = [W]::Run($h, 'FasterCompare', $c); Start-Sleep -Milliseconds 500; $n++
		[W]::Shot($h, 1300, 720, "$Out$n.png"); "$n '$c' sent: $ok, alive: $(-not $p.HasExited)$([W]::Carets($h))"
	}
} finally { if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force } }
