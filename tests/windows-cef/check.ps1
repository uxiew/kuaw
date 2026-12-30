# kuaw 真 CEF 的 Windows 真机验收。兼容系统自带的 Windows PowerShell 5.1，不需要管理员权限，也不联网。
#   自动检查：powershell -ExecutionPolicy Bypass -File check.ps1
#   手动部分：powershell -ExecutionPolicy Bypass -File check.ps1 -Manual            （加 -Windowed 换成原生子窗口模式）
# 结果都在 win11-results 里，最后打成 win11-results.zip。
param([switch]$Manual, [switch]$Windowed, [int]$TimeoutSec = 90)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue' # 5.1 的进度条会让解压慢好几倍
$Here = Split-Path -Parent $MyInvocation.MyCommand.Path
Set-Location $Here
$Out = Join-Path $Here 'win11-results'
$App = Join-Path $Here '安装 目录' # 故意带中文和空格
$Exe = Join-Path $App 'cef-check.exe'
$Zip = Join-Path $Here 'cef-check-1.0.0-windows-x64.zip'
$Started = Get-Date
$Items = New-Object System.Collections.ArrayList
$Utf8 = New-Object System.Text.UTF8Encoding($false)
New-Item -ItemType Directory -Force $Out | Out-Null

function Item([string]$name, [bool]$ok, $detail) {
  $text = ''
  if ($null -ne $detail) { if ($detail -is [string]) { $text = $detail } else { $text = ($detail | ConvertTo-Json -Depth 6 -Compress) } }
  [void]$Items.Add([pscustomobject]@{ name = $name; ok = $ok; detail = $text })
  $mark = '失败'; $color = 'Red'
  if ($ok) { $mark = '通过'; $color = 'Green' }
  Write-Host "$mark $name" -ForegroundColor $color
  if (-not $ok -and $text) { Write-Host "     $($text.Substring(0, [Math]::Min(600, $text.Length)))" }
}
function Note([string]$s) { Write-Host "   $s" -ForegroundColor DarkGray; [IO.File]::AppendAllText((Join-Path $Out 'log.txt'), "$(Get-Date -Format 'HH:mm:ss.fff') $s`r`n", $Utf8) }
function ReadJson([string]$path) {
  if (-not (Test-Path -LiteralPath $path)) { return $null }
  for ($i = 0; $i -lt 5; $i++) { try { return ([IO.File]::ReadAllText($path, $Utf8) | ConvertFrom-Json) } catch { Start-Sleep -Milliseconds 60 } } # 可能正写到一半
  return $null
}

# ---------- 截图、鼠标、键盘 ----------
$Native = $false
try {
  Add-Type -AssemblyName System.Drawing, System.Windows.Forms
  Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class KwNative {
  [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
  [StructLayout(LayoutKind.Explicit, Size = 40)] public struct INPUT {
    [FieldOffset(0)] public uint type;
    [FieldOffset(8)] public ushort vk; [FieldOffset(10)] public ushort scan; [FieldOffset(12)] public uint kflags;
    [FieldOffset(8)] public int dx; [FieldOffset(12)] public int dy; [FieldOffset(16)] public uint data; [FieldOffset(20)] public uint mflags;
  }
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref POINT p);
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int w, int hh, uint flags);
  [DllImport("user32.dll")] public static extern uint GetDpiForWindow(IntPtr h);
  [DllImport("user32.dll", SetLastError = true)] public static extern uint SendInput(uint n, INPUT[] i, int size);
  static void Send(INPUT a) { SendInput(1, new INPUT[] { a }, 40); System.Threading.Thread.Sleep(15); }
  public static void Click() { INPUT a = new INPUT(); a.mflags = 2; Send(a); a.mflags = 4; Send(a); }
  public static void Text(string s) { foreach (char c in s) { INPUT a = new INPUT(); a.type = 1; a.scan = c; a.kflags = 4; Send(a); a.kflags = 6; Send(a); } }
  public static void Key(ushort vk) { INPUT a = new INPUT(); a.type = 1; a.vk = vk; Send(a); a.kflags = 2; Send(a); }
}
'@
  [void][KwNative]::SetProcessDPIAware()
  $Native = $true
} catch { Note "截图和自动输入用不了：$($_.Exception.Message)" }

function Shot([string]$name) {
  if (-not $Native) { return $false }
  try {
    $b = [System.Windows.Forms.SystemInformation]::VirtualScreen
    $bmp = New-Object System.Drawing.Bitmap $b.Width, $b.Height
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.CopyFromScreen($b.Left, $b.Top, 0, 0, $bmp.Size)
    $bmp.Save((Join-Path $Out "$name.png"), [System.Drawing.Imaging.ImageFormat]::Png)
    $g.Dispose(); $bmp.Dispose()
    return $true
  } catch { Note "截图 $name 失败：$($_.Exception.Message)"; return $false }
}
function KillTree([int]$id) { cmd.exe /c "taskkill /PID $id /T /F >nul 2>&1" } # 在 PowerShell 里重定向的话，5.1 会把它的报错当成异常抛出来
function Kids { @(Get-Process -Name 'kuaw-cef-helper', 'cef-check' -ErrorAction SilentlyContinue) }

# ---------- 跑一次应用 ----------
function Launch([string]$name, [hashtable]$vars, [string]$bin) {
  $res = Join-Path $Out "$name.json"
  Get-ChildItem -LiteralPath $Out -Filter "$name.json*" -ErrorAction SilentlyContinue | Remove-Item -Force
  $all = @{ KUAW_CEF_LOG = '1'; KUAW_M32_OUT = $res; KUAW_M32_URL = $script:Url; KUAW_M32_BACKENDS = 'cef'; KUAW_M32_BAD = 'http://127.0.0.1:1/fail'; KUAW_DATA_DIR = (Join-Path $Here "data\$name"); KUAW_CEF_DIR = ''; KUAW_CEF_WINDOWED = ''; KUAW_CHECK_HOLD = ''; KUAW_M32_WANT = ''; KUAW_CHECK_PAGE = 'probe' }
  foreach ($k in $vars.Keys) { $all[$k] = $vars[$k] }
  foreach ($k in $all.Keys) { [Environment]::SetEnvironmentVariable($k, $all[$k], 'Process') } # 空串等于删掉这个变量
  if ($all.KUAW_CHECK_PAGE -eq 'bench') { foreach ($s in 'cef-input', 'cef-dialog') { [IO.File]::WriteAllText("$res.$s", '1') } }
  $p = Start-Process -FilePath $bin -WorkingDirectory (Split-Path -Parent $bin) -PassThru -RedirectStandardError (Join-Path $Out "$name.stderr.txt") -RedirectStandardOutput (Join-Path $Out "$name.stdout.txt")
  $null = $p.Handle # 5.1 里不先取一次句柄，退出后 ExitCode 是空的
  return $p
}
function Act($p, $step, [string]$name) {
  $p.Refresh()
  $h = $p.MainWindowHandle
  if ($Native -and $h -ne [IntPtr]::Zero) {
    if ($step.step -eq 'focus') {
      $s = [KwNative]::GetDpiForWindow($h) / 96.0
      if ($s -le 0) { $s = [double]$step.dpr }
      $pt = New-Object KwNative+POINT
      $pt.X = [int](($step.at.x + 300) * $s); $pt.Y = [int](($step.at.y + 42) * $s) # 编辑器第一行
      [void][KwNative]::SetWindowPos($h, [IntPtr](-1), 0, 0, 0, 0, 0x43) # 置顶，免得点到别的窗口上
      Start-Sleep -Milliseconds 200
      [void][KwNative]::ClientToScreen($h, [ref]$pt)
      [void][KwNative]::SetCursorPos($pt.X, $pt.Y)
      [KwNative]::Click()
      Note "$name：缩放 $s，点了屏幕 $($pt.X),$($pt.Y)"
    }
    if ($step.step -eq 'type') { [KwNative]::Key(0x24); [KwNative]::Text('你好abc'); [KwNative]::Key(0x08) } # Home、打字、退格
  }
  Start-Sleep -Milliseconds 400
  [void](Shot "$name-$($step.step)")
}
function Finish($p, [string]$name, [bool]$close) {
  $res = Join-Path $Out "$name.json"; $seen = ''; $end = (Get-Date).AddSeconds($TimeoutSec)
  while ((Get-Date) -lt $end -and -not $p.HasExited) {
    if ($close -and (Test-Path -LiteralPath $res)) { Start-Sleep -Milliseconds 300; break }
    $step = $null
    if (Test-Path -LiteralPath "$res.step") { $step = ReadJson "$res.step" }
    if ($step -and $step.step -ne $seen) { $seen = $step.step; try { Act $p $step $name } catch { Note "$name $seen 出错：$($_.Exception.Message)" }; [IO.File]::WriteAllText("$res.$seen.go", '1') }
    Start-Sleep -Milliseconds 50
  }
  $timeout = -not $p.HasExited -and -not (Test-Path -LiteralPath $res)
  if ($timeout) { [void](Shot "$name-卡住"); Note "$name 超过 $TimeoutSec 秒没结果" }
  $t = Get-Date
  if (-not $p.HasExited) { [void]$p.CloseMainWindow(); [void]$p.WaitForExit(15000) } # 和用户点右上角的叉一样
  $quit = [int]((Get-Date) - $t).TotalMilliseconds
  $killed = -not $p.HasExited
  if ($killed) { [void](Shot "$name-关不掉"); KillTree $p.Id; Start-Sleep -Milliseconds 500 }
  $code = $null
  if (-not $killed) { $code = $p.ExitCode }
  Start-Sleep -Milliseconds 800
  $left = @(Kids | ForEach-Object { "$($_.ProcessName) $($_.Id)" })
  if ($left.Count) { Kids | Stop-Process -Force -ErrorAction SilentlyContinue; Start-Sleep -Milliseconds 300 }
  $err = ''
  $ef = Join-Path $Out "$name.stderr.txt"
  if (Test-Path -LiteralPath $ef) { $err = [IO.File]::ReadAllText($ef, $Utf8) }
  $r = [pscustomobject]@{ r = (ReadJson $res); code = $code; hex = ''; killed = $killed; timeout = $timeout; quitMs = $quit; left = $left; err = $err }
  if ($null -ne $code) { $r.hex = '0x{0:X8}' -f $code }
  Note "$name：退出码 $($r.hex)，强杀 $killed，残留 $($left.Count)"
  return $r
}
function Run([string]$name, [hashtable]$vars, [string]$bin = '') { if (-not $bin) { $bin = $Exe }; $p = Launch $name $vars $bin; return (Finish $p $name ($vars.KUAW_CHECK_PAGE -eq 'bench')) }
function Clean($x) { return ($x.code -eq 0 -and -not $x.killed -and -not $x.timeout -and $x.left.Count -eq 0) }
function Why($x) {
  $r = $x.r; $f = $null; $e = $null; $c = $null
  if ($r) { $f = $r.fatal; $e = $r.errors; if ($r.cef) { $c = $r.cef.reason } }
  $tail = $x.err
  if ($tail.Length -gt 800) { $tail = $tail.Substring($tail.Length - 800) }
  return @{ exit = $x.hex; killed = $x.killed; timeout = $x.timeout; left = $x.left; fatal = $f; errors = $e; reason = $c; stderr = $tail }
}

# ---------- 准备 ----------
if ([Diagnostics.Process]::GetCurrentProcess().SessionId -eq 0) { Write-Host '现在是后台会话（比如 SSH 登录），开不出窗口。请在登录后的桌面上打开 PowerShell 再运行。' -ForegroundColor Red; exit 2 }
if ((Kids).Count) { Write-Host '上次的程序还开着，先关掉 cef-check 再跑。' -ForegroundColor Red; exit 2 }
$sums = @([IO.File]::ReadAllLines((Join-Path $Here 'SHA256SUMS.txt')) | Where-Object { $_ })
$wrong = @($sums | Where-Object { $h, $n = $_ -split '  ', 2; -not (Test-Path -LiteralPath (Join-Path $Here $n)) -or (Get-FileHash -LiteralPath (Join-Path $Here $n) -Algorithm SHA256).Hash -ne $h })
if ($wrong.Count) { Write-Host "文件传坏了或缺文件，重新拷一份：$($wrong -join '；')" -ForegroundColor Red; exit 2 }
if (-not (Test-Path -LiteralPath $Exe)) {
  Write-Host '解压安装包（约 300 MB）…'
  Expand-Archive -LiteralPath $Zip -DestinationPath $App -Force
}
Get-ChildItem -LiteralPath $Here -Recurse -File -ErrorAction SilentlyContinue | Where-Object { '.exe', '.dll' -contains $_.Extension } | Unblock-File -ErrorAction SilentlyContinue
Remove-Item -LiteralPath (Join-Path $Here 'port.txt') -Force -ErrorAction SilentlyContinue
$Server = Start-Process -FilePath (Join-Path $Here 'serve.exe') -ArgumentList 'web', 'port.txt' -WorkingDirectory $Here -PassThru
try {
  $port = ''
  for ($i = 0; $i -lt 100 -and -not $port; $i++) { Start-Sleep -Milliseconds 50; if (Test-Path -LiteralPath 'port.txt') { $port = [IO.File]::ReadAllText((Join-Path $Here 'port.txt')) } }
  if (-not $port) { Write-Host 'serve.exe 没起来，多半被杀毒软件拦了。放行后重跑。' -ForegroundColor Red; exit 2 }
  $Url = "http://127.0.0.1:$port"

  if ($Manual) {
    $w = ''; $tag = 'manual'
    if ($Windowed) { $w = '1'; $tag = 'manual-windowed' }
    $p = Launch $tag @{ KUAW_CHECK_PAGE = 'manual'; KUAW_CEF_WINDOWED = $w } $Exe
    Write-Host "按《验收步骤.md》第二部分操作。截图存到 $Out，做完点界面上的“保存记录”，再关窗口。"
    $p.WaitForExit()
    Start-Sleep -Seconds 1
    $left = @(Kids)
    Note "$tag：退出码 $('0x{0:X8}' -f $p.ExitCode)，残留 $($left.Count)，有记录 $(Test-Path -LiteralPath (Join-Path $Out "$tag.json"))"
    if ($left.Count) { Write-Host "关窗口后还剩 $($left.Count) 个进程，这是问题，已记下" -ForegroundColor Red; $left | Stop-Process -Force -ErrorAction SilentlyContinue }
  } else {
    # ---------- 机器情况：只记和排查有关的 ----------
    $os = Get-CimInstance Win32_OperatingSystem
    $env0 = [ordered]@{ os = "$($os.Caption) $($os.Version)"; memoryGB = [int]($os.TotalVisibleMemorySize / 1MB); gpu = @(Get-CimInstance Win32_VideoController | ForEach-Object { "$($_.Name) $($_.DriverVersion)" }); powershell = "$($PSVersionTable.PSVersion)"; native = $Native; webview2 = $null }
    foreach ($k in 'HKLM:\SOFTWARE\WOW6432Node\Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}', 'HKCU:\Software\Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}') { if (-not $env0.webview2 -and (Test-Path $k)) { $env0.webview2 = (Get-ItemProperty $k).pv } }
    [IO.File]::WriteAllText((Join-Path $Out 'machine.json'), ($env0 | ConvertTo-Json), $Utf8)
    Note ($env0 | ConvertTo-Json -Compress)

    foreach ($m in @(@('off', '离屏模式', ''), @('win', '原生子窗口模式', '1'))) {
      $t = $m[0]; $n = $m[1]; $mode = 'offscreen'
      if ($m[2]) { $mode = 'windowed' }

      $x = Run "probe-$t" @{ KUAW_CEF_WINDOWED = $m[2] }; $r = $x.r
      Item "$n：CEF 能启动，自动选中它，网页读得到标题" ($r -and $r.info.backend -eq 'cef' -and $r.cef.started -and $r.cef.mode -eq $mode -and $r.title -eq '探针页') (Why $x)
      Item "$n：正常退出（退出码 0），没有残留进程" (Clean $x) (Why $x)

      $x = Run "bench-$t" @{ KUAW_CEF_WINDOWED = $m[2]; KUAW_CHECK_PAGE = 'bench' }; $c = $null
      if ($x.r) { $c = $x.r.cef }
      $bad = @()
      if (-not $c) { $bad += '没有结果' } else {
        if ($c.ready.init -ne '预注入' -or $c.ready.ua -ne 'KuawM32/1.0') { $bad += '预注入脚本或 User-Agent' }
        if ($c.lines -ne 40 -or $c.keywords -ne 80) { $bad += 'Worker 分词' }
        if ($c.value.s -notlike '引号*🚀' -or $c.thrown -notlike '*boom-中文*') { $bad += '执行 JS 的返回值或异常' }
        if ($c.roundTrip.n -ne 200 -or -not $c.roundTrip.ordered) { $bad += '200 条消息' }
        if (-not $c.scrolled.visible -or $c.scrolled.clipH -ne 300) { $bad += '滚动裁剪' }
        if (-not $c.covered.occludedByModal -or -not $c.uncovered.visible) { $bad += '弹窗遮挡' }
        if ($c.two.title -ne '页面 two' -or $c.back.url -notlike '*/one' -or $c.forward.title -ne '页面 two' -or $c.jumped.title -ne '页面 one') { $bad += '导航和历史' }
        if ($c.based[1] -notlike '*/docs/' -or $c.error -notlike '*/fail*') { $bad += 'baseUrl 或错误事件' }
        if ($c.many -ne 4 -or $c.pending -eq 'HANG') { $bad += '多实例和销毁' }
      }
      Item "$n：完整业务页面（和 macOS、Linux 同一份）" ($bad.Count -eq 0 -and -not $x.r.fatal) @{ bad = $bad; why = (Why $x) }
      Item "$n：点叉关窗口，正常退出，没有残留进程（$($x.quitMs) 毫秒）" (Clean $x) (Why $x)
      Item "$n：界面渲染没有出错" ($x.err -notmatch '拒收') $x.err

      $x = Run "desk-$t" @{ KUAW_CEF_WINDOWED = $m[2]; KUAW_CHECK_PAGE = 'desk' }; $r = $x.r
      $web = $null
      if ($r) { $web = $r.web }
      Item "$n：Monaco 打开 2 万行并上色、能滚动（$($r.readyMs) 毫秒，$($r.scroll.fps) 帧/秒）" ($web -and $web.lineCount -eq 20001 -and $web.tokenKinds -gt 2 -and $r.scroll.top -gt 1000) @{ web = $web; scroll = $r.scroll; why = (Why $x) }
      Item "$n：Canvas 和 WebGL 颜色正确（$($web.renderer)）" ($web -and ($web.canvas2d -join ',') -eq '255,136,0,255' -and $web.webgl -and $web.webgl[2] -gt 240) @{ c = $web.canvas2d; gl = $web.webgl; renderer = $web.renderer }
      Item "$n：排版尺寸正确，跟着系统缩放（devicePixelRatio = $($web.layout.dpr)）" ($web -and $web.layout.side[2] -eq 180 -and $web.layout.art[2] -eq 220 -and [Math]::Abs($web.layout.ed[2] - ($web.layout.w - 400)) -lt 1) $web.layout
      Item "$n：3000 条消息来回，不丢不乱（$($r.flood.ms) 毫秒）" ($r -and $r.flood.n -eq 3000 -and $r.flood.wrong -eq 0 -and ($r.flood.page -join ',') -eq '3000,0') $r.flood
      Item "$n：真的鼠标点击、键盘打字进得了 Monaco" ($r -and $r.focused -and $r.line1 -like '你好ab//*') @{ focused = $r.focused; line1 = $r.line1; log = $r.log }
      Item "$n：工作台正常退出，没有残留进程" (Clean $x) (Why $x)
    }

    $a = Launch 'twin-a' @{ KUAW_CHECK_HOLD = '9000'; KUAW_DATA_DIR = (Join-Path $Here 'data\twin') } $Exe
    Start-Sleep -Milliseconds 2500
    $b = Launch 'twin-b' @{ KUAW_DATA_DIR = (Join-Path $Here 'data\twin') } $Exe
    [void]$b.WaitForExit(20000)
    $rb = ReadJson (Join-Path $Out 'twin-b.json'); $bcode = $null
    if ($b.HasExited) { $bcode = $b.ExitCode }
    $xa = Finish $a 'twin-a' $false
    Item '同一个应用开两份，网页都能用，互不影响' ($rb -and $rb.title -eq '探针页' -and $bcode -eq 0 -and $xa.r -and $xa.r.title -eq '探针页' -and $xa.code -eq 0) @{ b = $rb; bcode = $bcode; a = (Why $xa) }

    $alone = Join-Path $Here '只有 exe'
    New-Item -ItemType Directory -Force $alone | Out-Null
    Copy-Item -LiteralPath $Exe -Destination $alone -Force
    $x = Run 'alone' @{} (Join-Path $alone 'cef-check.exe')
    Item '只拷走 exe、没带 cef 目录：退回系统 WebView2，照样能用' ($x.r -and $x.r.info.backend -eq 'webview2' -and $x.r.title -eq '探针页' -and $x.code -eq 0) (Why $x)

    $x = Run 'relative' @{ KUAW_CEF_DIR = '.\cef'; KUAW_M32_WANT = 'cef' }
    Item 'KUAW_CEF_DIR 写相对路径不认，报出原因，应用不崩' ($x.r -and -not $x.r.cef.available -and "$($x.r.errors)" -match '绝对路径' -and $x.code -eq 0) (Why $x)
  }
} catch {
  Item '验收脚本自己没有中途出错（出错了说明后面的项目没跑到，不能算通过）' $false "$($_.Exception.Message) $($_.InvocationInfo.PositionMessage)"
} finally {
  if (-not $Server.HasExited) { $Server.Kill() }
  try { # 崩溃会记在系统日志里，带着出错模块和地址，一起收回来
    $ev = @(Get-WinEvent -FilterHashtable @{ LogName = 'Application'; ProviderName = 'Application Error', 'Windows Error Reporting'; StartTime = $Started } -ErrorAction SilentlyContinue | Where-Object { $_.Message -match 'cef-check|kuaw-cef-helper|libcef' } | ForEach-Object { "$($_.TimeCreated)`r`n$($_.Message)`r`n" })
    if ($ev.Count) { [IO.File]::AppendAllText((Join-Path $Out 'crashes.txt'), ($ev -join "`r`n"), $Utf8); Write-Host "系统日志里有 $($ev.Count) 条崩溃记录，已收进 crashes.txt" -ForegroundColor Red }
  } catch { Note "读系统日志失败：$($_.Exception.Message)" }
  if ($Items.Count) {
    $bad = @($Items | Where-Object { -not $_.ok }).Count
    [IO.File]::WriteAllText((Join-Path $Out 'summary.json'), (ConvertTo-Json @($Items) -Depth 4), $Utf8)
    $lines = @($Items | ForEach-Object { if ($_.ok) { "通过 $($_.name)" } else { "失败 $($_.name)`r`n     $($_.detail)" } }) + "合计 $($Items.Count) 项，失败 $bad"
    [IO.File]::WriteAllText((Join-Path $Out 'summary.txt'), ($lines -join "`r`n"), $Utf8)
    Write-Host "合计 $($Items.Count) 项，失败 $bad"
  }
  $pack = Join-Path $Here 'win11-results.zip'
  Remove-Item -LiteralPath $pack -Force -ErrorAction SilentlyContinue
  Compress-Archive -Path (Join-Path $Out '*') -DestinationPath $pack
  Write-Host "结果已打包：$pack"
}
