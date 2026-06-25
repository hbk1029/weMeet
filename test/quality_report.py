"""
质量评测汇总报告
用法: python quality_report.py <ref_dir> <deg_dir>

自动检测可用数据流（音频/摄像头/屏幕共享），调用 quality_audio_pesq.py 和
quality_video_psnr.py，汇总输出终端报告。
"""
import sys
import os
from quality_audio_pesq import main as audio_main
from quality_video_psnr import main as video_main


def has_data(directory, prefix):
    """检查目录中是否存在指定前缀的 .tsv 文件且非空"""
    tsv = os.path.join(directory, f'{prefix}.tsv')
    return os.path.exists(tsv) and os.path.getsize(tsv) > 0


def main(ref_dir, deg_dir):
    if not os.path.isdir(ref_dir):
        print(f"错误: 参考目录不存在 {ref_dir}")
        sys.exit(1)
    if not os.path.isdir(deg_dir):
        print(f"错误: 降质目录不存在 {deg_dir}")
        sys.exit(1)

    print("=" * 56)
    print("  音视频质量评测报告")
    print("=" * 56)
    print(f"  参考（发送端）: {ref_dir}")
    print(f"  降质（接收端）: {deg_dir}")
    print()

    results = {}

    # 音频
    if has_data(ref_dir, 'ref_audio') and has_data(deg_dir, 'deg_audio'):
        print("─" * 56)
        print("  音频质量 (PESQ)")
        print("─" * 56)
        r = audio_main(ref_dir, deg_dir)
        if r:
            results['audio'] = r
        print()
    else:
        print("[跳过] 无音频数据")

    # 摄像头视频
    if has_data(ref_dir, 'ref_camera') and has_data(deg_dir, 'deg_camera'):
        print("─" * 56)
        print("  视频质量 — 摄像头 (PSNR + SSIM)")
        print("─" * 56)
        r = video_main(ref_dir, deg_dir, 'camera')
        if r:
            results['camera'] = r
        print()
    else:
        print("[跳过] 无摄像头视频数据")

    # 屏幕共享视频
    if has_data(ref_dir, 'ref_screen') and has_data(deg_dir, 'deg_screen'):
        print("─" * 56)
        print("  视频质量 — 屏幕共享 (PSNR + SSIM)")
        print("─" * 56)
        r = video_main(ref_dir, deg_dir, 'screen')
        if r:
            results['screen'] = r
        print()
    else:
        print("[跳过] 无屏幕共享视频数据")

    # ──── 汇总 ────
    print("=" * 56)
    print("  汇总")
    print("=" * 56)

    if not results:
        print("  无可用数据，请检查数据目录")
        sys.exit(1)

    all_pass = True
    for name, r in results.items():
        if name == 'audio':
            mos = r['mos_mean']
            ok = mos >= 3.5
            status = "通过" if ok else "未通过"
            print(f"  音频 PESQ WB MOS: {mos:.3f}  [{status}] (阈值 3.5)")
            if not ok:
                all_pass = False
        else:
            psnr = r['psnr_mean']
            ssim = r['ssim_mean']
            psnr_ok = psnr >= 30
            ssim_ok = ssim >= 0.90
            status = "通过" if (psnr_ok and ssim_ok) else "未通过"
            print(f"  {name} PSNR: {psnr:.2f} dB [{('通过' if psnr_ok else '未通过')}] (阈值 30 dB)")
            print(f"  {name} SSIM: {ssim:.4f} [{('通过' if ssim_ok else '未通过')}] (阈值 0.90)")
            if not (psnr_ok and ssim_ok):
                all_pass = False

    print()
    if all_pass:
        print("  结论: 全部通过")
    else:
        print("  结论: 部分指标未达标")

    print("=" * 56)
    sys.exit(0 if all_pass else 1)


if __name__ == '__main__':
    if len(sys.argv) != 3:
        print(f"用法: python {sys.argv[0]} <ref_dir> <deg_dir>")
        print(f"示例: python {sys.argv[0]} C:/temp/quality_A/ C:/temp/quality_B/")
        sys.exit(1)
    main(sys.argv[1], sys.argv[2])
