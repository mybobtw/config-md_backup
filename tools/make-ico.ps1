# 由 download-three.svg 的圖形繪製 res\app.ico（16/32/48/256，PNG 壓縮）與 res\logo.png（256）
Add-Type -AssemblyName System.Drawing
$out  = Join-Path $PSScriptRoot '..\res\app.ico'
$logo = Join-Path $PSScriptRoot '..\res\logo.png'
function New-RoundRect($x,$y,$w,$h,$r) {
  $p = New-Object Drawing.Drawing2D.GraphicsPath; $d = 2*$r
  $p.AddArc($x,$y,$d,$d,180,90); $p.AddArc($x+$w-$d,$y,$d,$d,270,90)
  $p.AddArc($x+$w-$d,$y+$h-$d,$d,$d,0,90); $p.AddArc($x,$y+$h-$d,$d,$d,90,90)
  $p.CloseFigure(); $p
}
function Render($n) {
  $b = New-Object Drawing.Bitmap $n,$n,([Drawing.Imaging.PixelFormat]::Format32bppArgb)
  $g = [Drawing.Graphics]::FromImage($b); $g.SmoothingMode='AntiAlias'; $g.Clear([Drawing.Color]::Transparent)
  $g.ScaleTransform($n/48.0,$n/48.0)
  # 圓角方塊：填色 #2F88FF，外框 #333，線寬 4（SVG 座標 48x48）
  $fill = New-Object Drawing.SolidBrush ([Drawing.Color]::FromArgb(0x2F,0x88,0xFF))
  $edge = New-Object Drawing.Pen ([Drawing.Color]::FromArgb(0x33,0x33,0x33)),4
  $edge.LineJoin = 'Round'
  $rr = New-RoundRect 6 6 36 36 3
  $g.FillPath($fill,$rr); $g.DrawPath($edge,$rr)
  # 白色線條：人字形箭頭、豎線、頂部橫線（平頭端點）
  $wp = New-Object Drawing.Pen ([Drawing.Color]::White),4
  $wp.LineJoin = 'Round'
  $g.DrawLines($wp,[Drawing.PointF[]]@([Drawing.PointF]::new(32,28),[Drawing.PointF]::new(24,36),[Drawing.PointF]::new(16,28)))
  $g.DrawLine($wp,24,20,24,35.5)
  $g.DrawLine($wp,16,14,32,14)
  $ms = New-Object IO.MemoryStream; $b.Save($ms,[Drawing.Imaging.ImageFormat]::Png); $g.Dispose(); $b.Dispose(); ,$ms.ToArray()
}
[IO.File]::WriteAllBytes($logo,(Render 256))
$sizes = 16,32,48,256; $imgs = $sizes | ForEach-Object { ,(Render $_) }
$fs = [IO.File]::Create($out); $w = New-Object IO.BinaryWriter $fs
$w.Write([uint16]0); $w.Write([uint16]1); $w.Write([uint16]$sizes.Count)
$off = 6 + 16*$sizes.Count
for($i=0;$i -lt $sizes.Count;$i++){ $s=$sizes[$i]; $d=if($s -ge 256){0}else{$s}
  $w.Write([byte]$d);$w.Write([byte]$d);$w.Write([byte]0);$w.Write([byte]0);$w.Write([uint16]1);$w.Write([uint16]32)
  $w.Write([uint32]$imgs[$i].Length);$w.Write([uint32]$off);$off+=$imgs[$i].Length }
foreach($im in $imgs){ $w.Write($im) }
$w.Close(); $fs.Close()
