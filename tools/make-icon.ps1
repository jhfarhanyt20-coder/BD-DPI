# Generates src\bddpi.ico (16-256 px, PNG frames): black rounded tile + cyan mouse mark.
Add-Type -AssemblyName System.Drawing
$out = Join-Path $PSScriptRoot "..\src\bddpi.ico"
$sizes = 16, 24, 32, 48, 64, 128, 256
$pngs = @()

function RoundRect($x, $y, $w, $h, $r) {
    $p = New-Object System.Drawing.Drawing2D.GraphicsPath
    $d = $r * 2
    $p.AddArc($x, $y, $d, $d, 180, 90); $p.AddArc($x + $w - $d, $y, $d, $d, 270, 90)
    $p.AddArc($x + $w - $d, $y + $h - $d, $d, $d, 0, 90); $p.AddArc($x, $y + $h - $d, $d, $d, 90, 90)
    $p.CloseFigure(); return $p
}

foreach ($s in $sizes) {
    $bmp = New-Object System.Drawing.Bitmap $s, $s, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = 'AntiAlias'; $g.PixelOffsetMode = 'HighQuality'
    $g.Clear([System.Drawing.Color]::Transparent)
    $cyan = [System.Drawing.Color]::FromArgb(255, 0, 209, 255)

    # tile
    $tile = RoundRect 0 0 ($s - 1) ($s - 1) ($s * 0.22)
    $lg = New-Object System.Drawing.Drawing2D.LinearGradientBrush (New-Object System.Drawing.Point 0, 0), (New-Object System.Drawing.Point 0, $s), ([System.Drawing.Color]::FromArgb(255, 26, 26, 32)), ([System.Drawing.Color]::FromArgb(255, 0, 0, 0))
    $g.FillPath($lg, $tile)
    if ($s -ge 32) {
        $pen = New-Object System.Drawing.Pen ([System.Drawing.Color]::FromArgb(255, 40, 40, 48)), ([Math]::Max(1, $s / 64))
        $g.DrawPath($pen, $tile)
    }
    # glow
    if ($s -ge 48) {
        $gp = New-Object System.Drawing.Drawing2D.GraphicsPath
        $gp.AddEllipse($s * 0.12, $s * 0.12, $s * 0.76, $s * 0.76)
        $pb = New-Object System.Drawing.Drawing2D.PathGradientBrush $gp
        $pb.CenterColor = [System.Drawing.Color]::FromArgb(70, 0, 209, 255)
        $pb.SurroundColors = @([System.Drawing.Color]::FromArgb(0, 0, 209, 255))
        $g.FillPath($pb, $gp)
    }
    # mouse mark
    $mh = $s * 0.62; $mw = $mh * 0.64; $mx = ($s - $mw) / 2; $my = ($s - $mh) / 2
    $pw = [Math]::Max(1.3, $s * 0.065)
    $pen = New-Object System.Drawing.Pen $cyan, $pw
    $body = RoundRect $mx $my $mw $mh ($mw / 2 - 0.01)
    $g.DrawPath($pen, $body)
    $g.DrawLine($pen, [single]($mx + $mw * 0.08), [single]($my + $mh * 0.42), [single]($mx + $mw * 0.92), [single]($my + $mh * 0.42))
    $g.DrawLine($pen, [single]($mx + $mw / 2), [single]($my + $mh * 0.03), [single]($mx + $mw / 2), [single]($my + $mh * 0.42))
    $wb = New-Object System.Drawing.SolidBrush $cyan
    $wheel = RoundRect ($mx + $mw / 2 - $mh * 0.06) ($my + $mh * 0.12) ($mh * 0.12) ($mh * 0.2) ($mh * 0.06 - 0.01)
    $g.FillPath($wb, $wheel)
    $g.Dispose()

    $ms = New-Object System.IO.MemoryStream
    $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
    $pngs += , $ms.ToArray()
    $bmp.Dispose()
}

# write .ico container
$fs = [System.IO.File]::Create($out)
$bw = New-Object System.IO.BinaryWriter $fs
$bw.Write([UInt16]0); $bw.Write([UInt16]1); $bw.Write([UInt16]$sizes.Count)
$offset = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++) {
    $s = $sizes[$i]; $d = $pngs[$i]
    $bw.Write([byte]($(if ($s -ge 256) { 0 } else { $s }))); $bw.Write([byte]($(if ($s -ge 256) { 0 } else { $s })))
    $bw.Write([byte]0); $bw.Write([byte]0); $bw.Write([UInt16]1); $bw.Write([UInt16]32)
    $bw.Write([UInt32]$d.Length); $bw.Write([UInt32]$offset)
    $offset += $d.Length
}
foreach ($d in $pngs) { $bw.Write($d) }
$bw.Close()

# preview png for checking
$prev = Join-Path $PSScriptRoot "icon-preview.png"
[System.IO.File]::WriteAllBytes($prev, $pngs[-1])
"wrote $out"
