[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$DirA,
    [Parameter(Mandatory = $true)][string]$DirB,
    # Per-channel absolute difference above which a pixel counts as "different".
    [int]$Tolerance = 0,
    # Optional: write <image>_diff.png masks (A dimmed, differing pixels in red) into this directory.
    [string]$MaskDir = ''
)

# Pixel-wise comparison of same-named PNG captures from two harness runs.
# Reports differing pixel count/ratio, max channel delta and mean absolute delta per image.

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
if (-not ('OotCaptureDiff' -as [type])) {
    Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @'
using System;
using System.Drawing;
using System.Drawing.Imaging;
using System.Runtime.InteropServices;
public static class OotCaptureDiff {
    // Returns { diffPixels, maxDelta, sumAbsDelta, width, height } or null on size mismatch.
    // When maskPath is non-empty, writes image A dimmed to 25% with differing pixels painted red.
    public static double[] Compare(string pathA, string pathB, int tolerance, string maskPath) {
        using (var a = new Bitmap(pathA))
        using (var b = new Bitmap(pathB)) {
            if (a.Width != b.Width || a.Height != b.Height) return null;
            var rect = new Rectangle(0, 0, a.Width, a.Height);
            var da = a.LockBits(rect, ImageLockMode.ReadOnly, PixelFormat.Format32bppArgb);
            var db = b.LockBits(rect, ImageLockMode.ReadOnly, PixelFormat.Format32bppArgb);
            int n = da.Stride * a.Height;
            var ba = new byte[n];
            var bb = new byte[n];
            Marshal.Copy(da.Scan0, ba, 0, n);
            Marshal.Copy(db.Scan0, bb, 0, n);
            a.UnlockBits(da);
            b.UnlockBits(db);
            long diff = 0; int maxD = 0; double sum = 0;
            byte[] mask = string.IsNullOrEmpty(maskPath) ? null : new byte[n];
            for (int i = 0; i < n; i += 4) {
                int d0 = Math.Abs(ba[i] - bb[i]), d1 = Math.Abs(ba[i + 1] - bb[i + 1]), d2 = Math.Abs(ba[i + 2] - bb[i + 2]);
                int m = Math.Max(d0, Math.Max(d1, d2));
                if (m > tolerance) diff++;
                if (m > maxD) maxD = m;
                sum += d0 + d1 + d2;
                if (mask != null) {
                    bool hit = m > tolerance;
                    mask[i] = hit ? (byte)0 : (byte)(ba[i] / 4);
                    mask[i + 1] = hit ? (byte)0 : (byte)(ba[i + 1] / 4);
                    mask[i + 2] = hit ? (byte)255 : (byte)(ba[i + 2] / 4);
                    mask[i + 3] = 255;
                }
            }
            if (mask != null) {
                using (var outBmp = new Bitmap(a.Width, a.Height, PixelFormat.Format32bppArgb)) {
                    var dm = outBmp.LockBits(rect, ImageLockMode.WriteOnly, PixelFormat.Format32bppArgb);
                    Marshal.Copy(mask, 0, dm.Scan0, n);
                    outBmp.UnlockBits(dm);
                    outBmp.Save(maskPath, ImageFormat.Png);
                }
            }
            return new double[] { diff, maxD, sum, a.Width, a.Height };
        }
    }
}
'@
}

$DirA = (Resolve-Path -LiteralPath $DirA).Path
$DirB = (Resolve-Path -LiteralPath $DirB).Path

$results = foreach ($fa in (Get-ChildItem -LiteralPath $DirA -Filter *.png | Sort-Object Name)) {
    $pb = Join-Path $DirB $fa.Name
    if (-not (Test-Path -LiteralPath $pb)) {
        [pscustomobject]@{ image = $fa.Name; status = 'MISSING_IN_B' }
        continue
    }
    $maskPath = ''
    if (-not [string]::IsNullOrWhiteSpace($MaskDir)) {
        New-Item -ItemType Directory -Force -Path $MaskDir | Out-Null
        $maskPath = Join-Path (Resolve-Path -LiteralPath $MaskDir).Path ($fa.BaseName + '_diff.png')
    }
    $r = [OotCaptureDiff]::Compare($fa.FullName, $pb, $Tolerance, $maskPath)
    if ($null -eq $r) {
        [pscustomobject]@{ image = $fa.Name; status = 'SIZE_MISMATCH' }
        continue
    }
    $px = $r[3] * $r[4]
    [pscustomobject]@{
        image = $fa.Name; status = $(if ($r[0] -eq 0) { 'IDENTICAL' } else { 'DIFF' })
        diff_pixels = [long]$r[0]; diff_ratio = [math]::Round($r[0] / $px, 6)
        max_delta = [int]$r[1]; mean_abs_delta = [math]::Round($r[2] / ($px * 3), 4)
    }
}
$results
