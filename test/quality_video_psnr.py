"""
视频质量评测：PSNR + SSIM
用法: python quality_video_psnr.py <ref_dir> <deg_dir> <stream>
stream: camera 或 screen
读取 ref_<stream>.bin/tsv 和 deg_<stream>.bin/tsv，captureMs 窗口匹配后计算 PSNR + SSIM。
"""
import sys
import os
import io
import numpy as np
from PIL import Image


def ssim(a, b):
    """纯 numpy SSIM (Wang-Bovik 2004)，K1=0.01, K2=0.03, L=255"""
    K1, K2 = 0.01, 0.03
    L = 255.0
    C1 = (K1 * L) ** 2
    C2 = (K2 * L) ** 2

    a = a.astype(np.float64)
    b = b.astype(np.float64)

    mu_a = a.mean()
    mu_b = b.mean()
    sigma_a = np.sqrt(((a - mu_a) ** 2).mean())
    sigma_b = np.sqrt(((b - mu_b) ** 2).mean())
    sigma_ab = ((a - mu_a) * (b - mu_b)).mean()

    ssim_val = ((2 * mu_a * mu_b + C1) * (2 * sigma_ab + C2)) / \
               ((mu_a ** 2 + mu_b ** 2 + C1) * (sigma_a ** 2 + sigma_b ** 2 + C2))
    return float(ssim_val)


def load_pngs(png_path, tsv_path):
    """从 .bin + .tsv 加载 (captureMs, np_uint8_BGR) 列表"""
    with open(png_path, 'rb') as f:
        raw = f.read()

    frames = []
    with open(tsv_path, 'r') as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("capture_ms"):
                continue
            parts = line.split('\t')
            capture_ms = int(parts[0])
            offset = int(parts[1])
            size = int(parts[2])
            png_data = raw[offset:offset + size]
            try:
                img = Image.open(io.BytesIO(png_data))
                arr = np.array(img.convert('RGB'))  # H×W×3 uint8
                frames.append((capture_ms, arr))
            except Exception as e:
                print(f"  [WARN] PNG @{capture_ms}ms 解码失败: {e}")

    return frames


def align_frames(ref_frames, deg_frames):
    """用 MSE 找到最佳偏移量后顺序配对（跨进程时钟独立）"""
    ref_frames.sort(key=lambda x: x[0])
    deg_frames.sort(key=lambda x: x[0])

    if len(ref_frames) < len(deg_frames):
        return []

    # 取前 10 帧计算最佳偏移
    sample = min(10, len(deg_frames))
    best_offset, best_mse = 0, float('inf')
    max_shift = len(ref_frames) - len(deg_frames)
    for offset in range(0, max_shift + 1, max(1, max_shift // 50)):
        total_mse = 0.0
        for i in range(sample):
            r, d = ref_frames[offset + i][1], deg_frames[i][1]
            h = min(r.shape[0], d.shape[0])
            w = min(r.shape[1], d.shape[1])
            total_mse += np.mean((r[:h,:w].astype(np.float64) - d[:h,:w].astype(np.float64)) ** 2)
        if total_mse < best_mse:
            best_mse = total_mse
            best_offset = offset

    n = min(len(ref_frames) - best_offset, len(deg_frames))
    pairs = [(ref_frames[best_offset + i][1], deg_frames[i][1]) for i in range(n)]
    return pairs


def compute_metrics(pairs):
    """计算每对 PSNR + SSIM"""
    psnr_vals, ssim_vals = [], []
    for i, (ref, deg) in enumerate(pairs):
        # 确保尺寸一致
        if ref.shape != deg.shape:
            # 裁剪到较小尺寸
            h = min(ref.shape[0], deg.shape[0])
            w = min(ref.shape[1], deg.shape[1])
            ref = ref[:h, :w]
            deg = deg[:h, :w]

        # PSNR
        mse = np.mean((ref.astype(np.float64) - deg.astype(np.float64)) ** 2)
        if mse < 1e-10:
            psnr = 100.0
        else:
            psnr = 20 * np.log10(255.0 / np.sqrt(mse))
        psnr_vals.append(psnr)

        # SSIM (转灰度计算)
        ref_gray = 0.299 * ref[:,:,0] + 0.587 * ref[:,:,1] + 0.114 * ref[:,:,2]
        deg_gray = 0.299 * deg[:,:,0] + 0.587 * deg[:,:,1] + 0.114 * deg[:,:,2]
        ssim_vals.append(ssim(ref_gray, deg_gray))

    return psnr_vals, ssim_vals


def main(ref_dir, deg_dir, stream):
    ref_bin = os.path.join(ref_dir, f'ref_{stream}.bin')
    ref_tsv = os.path.join(ref_dir, f'ref_{stream}.tsv')
    deg_bin = os.path.join(deg_dir, f'deg_{stream}.bin')
    deg_tsv = os.path.join(deg_dir, f'deg_{stream}.tsv')

    for path in [ref_bin, ref_tsv, deg_bin, deg_tsv]:
        if not os.path.exists(path):
            print(f"错误: 文件不存在 {path}")
            return None

    print(f"加载参考帧 ({stream}): {ref_bin}")
    ref_frames = load_pngs(ref_bin, ref_tsv)
    print(f"  共 {len(ref_frames)} 帧")

    print(f"加载降质帧 ({stream}): {deg_bin}")
    deg_frames = load_pngs(deg_bin, deg_tsv)
    print(f"  共 {len(deg_frames)} 帧")

    if not ref_frames or not deg_frames:
        print("错误: 无有效帧数据")
        return None

    print("对齐帧...")
    pairs = align_frames(ref_frames, deg_frames)
    print(f"  对齐 {len(pairs)} 对")

    if not pairs:
        print("错误: 无匹配帧")
        return None

    print("计算 PSNR + SSIM...")
    psnr_vals, ssim_vals = compute_metrics(pairs)

    result = {
        'psnr_mean': float(np.mean(psnr_vals)),
        'psnr_median': float(np.median(psnr_vals)),
        'psnr_min': float(np.min(psnr_vals)),
        'psnr_max': float(np.max(psnr_vals)),
        'ssim_mean': float(np.mean(ssim_vals)),
        'ssim_median': float(np.median(ssim_vals)),
        'ssim_min': float(np.min(ssim_vals)),
        'ssim_max': float(np.max(ssim_vals)),
        'paired_frames': len(pairs),
    }

    print(f"\n视频质量 ({stream}):")
    print(f"  PSNR: {result['psnr_mean']:.2f} dB (均值), "
          f"范围 [{result['psnr_min']:.2f}, {result['psnr_max']:.2f}]")
    print(f"  SSIM: {result['ssim_mean']:.4f} (均值), "
          f"范围 [{result['ssim_min']:.4f}, {result['ssim_max']:.4f}]")
    print(f"  配对帧: {result['paired_frames']}")
    print(f"  PSNR: {'达标 (>=30dB)' if result['psnr_mean'] >= 30 else '未达标 (<30dB)'}")
    print(f"  SSIM: {'达标 (>=0.90)' if result['ssim_mean'] >= 0.90 else '未达标 (<0.90)'}")

    return result


if __name__ == '__main__':
    if len(sys.argv) != 4:
        print(f"用法: python {sys.argv[0]} <ref_dir> <deg_dir> <camera|screen>")
        sys.exit(1)
    main(sys.argv[1], sys.argv[2], sys.argv[3])
