param(
  [Parameter(Mandatory=$true)][string]$PkgDir,
  [Parameter(Mandatory=$true)][string]$OutGp4,
  [Parameter(Mandatory=$true)][string]$ContentId
)

$ErrorActionPreference = 'Stop'

$pkgDirFull = (Resolve-Path $PkgDir).Path
$outFull = [System.IO.Path]::GetFullPath($OutGp4)

# Collect files relative to pkg dir
$files = Get-ChildItem -LiteralPath $pkgDirFull -Recurse -File | ForEach-Object {
  $rel = $_.FullName.Substring($pkgDirFull.Length).TrimStart('\','/') -replace '\\','/'
  [PSCustomObject]@{ Rel = $rel; Full = $_.FullName }
} | Sort-Object Rel

function Esc([string]$s) {
  return [System.Security.SecurityElement]::Escape($s)
}

# Build rootdir tree
$root = @{}
foreach ($f in $files) {
  $parts = $f.Rel -split '/'
  $node = $root
  for ($i = 0; $i -lt $parts.Length - 1; $i++) {
    $p = $parts[$i]
    if (-not $node.ContainsKey($p)) { $node[$p] = @{} }
    $node = $node[$p]
  }
}

function Write-Dir($name, $node, $indent) {
  $pad = '  ' * $indent
  $children = @($node.Keys | Sort-Object)
  if ($children.Count -eq 0) {
    return "${pad}<dir targ_name=""$(Esc $name)"" />"
  }
  $lines = @("${pad}<dir targ_name=""$(Esc $name)"">")
  foreach ($c in $children) {
    $lines += Write-Dir $c $node[$c] ($indent + 1)
  }
  $lines += "${pad}</dir>"
  return ($lines -join "`n")
}

# Determine top-level dirs
$top = @($root.Keys | Sort-Object)

# orig_path is relative to the GP4 file location. We place GP4 in build/ and
# package content in build/pkg/, so prefix orig paths with "pkg/".
$sb = New-Object System.Text.StringBuilder
[void]$sb.AppendLine('<?xml version="1.0"?>')
[void]$sb.AppendLine('<psproject xmlns:xsd="http://www.w3.org/2001/XMLSchema" xmlns:xsi="http://www.w3.org/2001/XMLSchema-instance" fmt="gp4" version="1000">')
[void]$sb.AppendLine('  <volume>')
[void]$sb.AppendLine('    <volume_type>pkg_ps4_app</volume_type>')
[void]$sb.AppendLine('    <volume_id>PS4VOLUME</volume_id>')
[void]$sb.AppendLine('    <volume_ts>' + (Get-Date -Format 'yyyy-MM-dd HH:mm:ss') + '</volume_ts>')
[void]$sb.AppendLine('    <package content_id="' + (Esc $ContentId) + '" passcode="00000000000000000000000000000000" storage_type="digital50" app_type="full" />')
[void]$sb.AppendLine('    <chunk_info chunk_count="1" scenario_count="1">')
[void]$sb.AppendLine('      <chunks>')
[void]$sb.AppendLine('        <chunk id="0" layer_no="0" label="Chunk #0" />')
[void]$sb.AppendLine('      </chunks>')
[void]$sb.AppendLine('      <scenarios default_id="0">')
[void]$sb.AppendLine('        <scenario id="0" type="sp" initial_chunk_count="1" label="Scenario #0">0</scenario>')
[void]$sb.AppendLine('      </scenarios>')
[void]$sb.AppendLine('    </chunk_info>')
[void]$sb.AppendLine('  </volume>')
[void]$sb.AppendLine('  <files img_no="0">')
foreach ($f in $files) {
  $rel = $f.Rel
  $orig = 'pkg/' + $rel
  [void]$sb.AppendLine('    <file targ_path="' + (Esc $rel) + '" orig_path="' + (Esc $orig) + '" />')
}
[void]$sb.AppendLine('  </files>')
[void]$sb.AppendLine('  <rootdir>')
foreach ($t in $top) {
  # Only emit dirs; top-level files (like eboot.bin) don't get a dir entry
  $isDir = $false
  foreach ($f in $files) { if ($f.Rel.StartsWith($t + '/')) { $isDir = $true; break } }
  if ($isDir) {
    [void]$sb.AppendLine((Write-Dir $t $root[$t] 2))
  }
}
[void]$sb.AppendLine('  </rootdir>')
[void]$sb.AppendLine('</psproject>')

[System.IO.File]::WriteAllText($outFull, $sb.ToString(), [System.Text.Encoding]::UTF8)
Write-Host "Generated GP4 with $($files.Count) files: $outFull"
