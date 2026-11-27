# 把 csTimer 的 src/index.php 转成可静态访问的 index.local.html
# 只做一件事：把两处 PHP include 就地展开成静态内容，其余字节原样保留
# 不会修改 index.php 本身
param(
    [string]$Src  = 'F:\cstimer-src\src',
    [string]$Lang = 'zh-cn'
)

$ErrorActionPreference = 'Stop'
$utf8 = New-Object System.Text.UTF8Encoding($false)

$indexPath = Join-Path $Src 'index.php'
$detPath   = Join-Path $Src 'lang\langDet.php'
$langJs    = Join-Path $Src "lang\$Lang.js"
$langPhp   = Join-Path $Src "lang\$Lang.php"

foreach ($p in @($indexPath, $detPath, $langJs, $langPhp)) {
    if (-not (Test-Path -LiteralPath $p)) { throw "缺少文件: $p" }
}

$index = [IO.File]::ReadAllText($indexPath, [Text.Encoding]::UTF8)
$det   = [IO.File]::ReadAllText($detPath,   [Text.Encoding]::UTF8)

# 1. 版本号
$m = [regex]::Match($det, '\$version = "([^"]*)"')
if (-not $m.Success) { throw 'langDet.php 中找不到 $version' }
$version = $m.Groups[1].Value

# 2. 语言集合与语言名列表（原样搬过来）
$langSet = ([regex]::Match($det, "var LANG_SET = '([^']*)'")).Groups[1].Value
$langStr = ([regex]::Match($det, "var LANG_STR = '([^']*)'")).Groups[1].Value
if (-not $langSet -or -not $langStr) { throw 'langDet.php 中找不到 LANG_SET / LANG_STR' }

# 3. 目标语言的 title / keywords 块
$lines = $det -split "`r?`n"
$start = $null
for ($i = 0; $i -lt $lines.Count; $i++) {
    if ($lines[$i] -like "*`$lang == `"$Lang`") { ?>*") { $start = $i + 1; break }
}
if ($null -eq $start) { throw "langDet.php 中找不到语言分支: $Lang" }
$end = $start
for ($i = $start; $i -lt $lines.Count; $i++) { if ($lines[$i] -like '<?php*') { $end = $i; break } }
$titleBlock = (($lines[$start..($end - 1)]) -join "`r`n").TrimEnd()

$headBlock = @"
$titleBlock
  <script type="text/javascript">
var CSTIMER_VERSION = '$version';
var LANG_SET = '$langSet';
var LANG_STR = '$langStr';
var LANG_CUR = '$Lang';
  </script>
  <script type="text/javascript" src="lang/$Lang.js"></script>
"@

# 4. about 面板：展开 zh-cn.php，去掉残留 PHP 标签
$about = [IO.File]::ReadAllText($langPhp, [Text.Encoding]::UTF8)
$about = $about.Replace('<?php echo $version;?>', $version)
$about = $about.Replace("<?php include('lang.php') ?>", [IO.File]::ReadAllText((Join-Path $Src 'lang\lang.php'), [Text.Encoding]::UTF8))
$about = [regex]::Replace($about, '\<\?php[^?]*\?\>', '')
$about = $about.TrimEnd()

# 5. 替换两处 include
$out = $index.Replace("<?php include('lang/langDet.php');?>", $headBlock)
$out = $out.Replace("<?php include('lang/'.`$lang.'.php') ?>", $about)
# 兜底：清掉任何漏网的 PHP 片段
$out = [regex]::Replace($out, '\<\?php[^?]*\?\>', '')

if ($out.Contains('<?php')) { throw '仍有未处理的 PHP 标记，请检查 index.php 结构' }

$target = Join-Path $Src 'index.local.html'
[IO.File]::WriteAllText($target, $out, $utf8)

# 6. 自检：引用的 js 文件是否都存在
$missing = @()
$refs = [regex]::Matches($out, 'src="js/([^"]+)"') | ForEach-Object { $_.Groups[1].Value }
foreach ($r in $refs) {
    $f = Join-Path $Src ('js\' + ($r -replace '/', '\'))
    if (-not (Test-Path -LiteralPath $f)) { $missing += $r }
}

Write-Host ("已生成: " + $target)
Write-Host ("语言: " + $Lang + "   版本: " + $version + "   引用脚本: " + $refs.Count + " 个")
if ($missing.Count -gt 0) {
    Write-Host ("[警告] 缺失脚本 " + $missing.Count + " 个:") -ForegroundColor Yellow
    $missing | ForEach-Object { Write-Host ("   - " + $_) }
} else {
    Write-Host "所有引用的 js 均存在"
}
