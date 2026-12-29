"""虚拟触摸屏的可选 Tk 交互窗口。

show() 按 1:1 像素显示 frame() 返回的 RGB888 帧，并把鼠标按下、拖动、抬起
转换为 step() 调用。Tkinter 在 show() 内部延迟导入，所以没有 Tk 或没有显示
环境时仍可导入本模块。
"""

import time

__all__ = ["show"]

# 定时刷新周期（毫秒，约 60 Hz）。虚拟时间取自 time.monotonic()，
# 因此即使某帧渲染较慢，虚拟时钟也不会落后于真实时间。
_TICK_MS = 15


def show(width, height, step, frame):
    """打开窗口实时显示画面并接收触摸输入，直到窗口关闭才返回。

    Args:
        width, height: 屏幕宽高（像素，正整数）。
        step: step(ms, x, y, pressed) 同步回调。它设置当前触摸状态，并把虚拟
            时间推进 ms 毫秒；x、y 是屏内整数坐标，pressed 是 bool。
        frame: frame() 同步回调，返回 RGB888、自上而下排列的字节串
            （bytes/bytearray/memoryview），长度为 width * height * 3。

    行为:
        - 鼠标左键按下、拖动、抬起分别立即调用 step(0, x, y, True/True/False)，
          拖动超出画面时坐标夹到屏内；快速点击逐个送达，不会因定时采样丢失。
        - 定时器即使没有任何输入也持续调用 step(elapsed_ms, ...) 并重绘。
        - 窗口失去焦点或关闭时，若触摸仍被按住，会先 step(0, x, y, False) 释放。
        - step/frame 抛出的异常不会被 Tk 吞掉：先关闭窗口，再原样重新抛给调用方。
    """
    for name, value in (("width", width), ("height", height)):
        if isinstance(value, bool) or not isinstance(value, int) or value <= 0:
            raise ValueError("%s 必须是正整数，实际为 %r" % (name, value))
    if not callable(step):
        raise TypeError("step 必须可调用")
    if not callable(frame):
        raise TypeError("frame 必须可调用")

    try:
        import tkinter as tk
    except ImportError as exc:
        raise ImportError(
            "viewer.show() 需要 Tkinter，但当前 Python 无法导入 Tkinter（%s）。"
            "请安装带 Tk 支持的解释器（Windows/macOS 用 python.org 安装包；"
            "Debian/Ubuntu 可执行 sudo apt install python3-tk），或改用无窗口方式运行。" % exc
        ) from exc

    root = tk.Tk()
    root.title("Virtual Touch Screen %dx%d" % (width, height))
    root.resizable(False, False)

    canvas = tk.Canvas(
        root, width=width, height=height, highlightthickness=0, bd=0, bg="black"
    )
    canvas.pack()
    image_item = canvas.create_image(0, 0, anchor="nw")

    header = ("P6\n%d %d\n255\n" % (width, height)).encode("ascii")
    expected = width * height * 3
    photo = None                      # 保持当前 PhotoImage 存活
    x, y = width // 2, height // 2    # 最近一次屏内指针位置
    pressed = False
    last_tick = 0.0
    timer_id = None                   # 待触发的 after 定时器，退出前需取消
    failure = None

    def report_exception(exc_type, exc, tb):
        """接住 Tk 回调里的异常，退出事件循环后交还给 show() 的调用方。"""
        nonlocal failure
        if failure is None:
            failure = exc
            try:
                root.quit()
            except tk.TclError:
                pass

    # Tkinter 会吞掉回调异常并调用此方法；替换它即可让错误传给调用方。
    root.report_callback_exception = report_exception

    def track(event):
        nonlocal x, y
        x = min(max(event.x, 0), width - 1)
        y = min(max(event.y, 0), height - 1)

    def on_press(event):
        nonlocal pressed
        track(event)
        pressed = True
        step(0, x, y, True)

    def on_drag(event):
        track(event)
        if pressed:
            step(0, x, y, True)

    def on_release(event):
        nonlocal pressed
        track(event)
        pressed = False
        step(0, x, y, False)

    def release():
        nonlocal pressed
        if pressed:
            pressed = False
            step(0, x, y, False)

    def on_focus_out(event=None):
        # 焦点仍在同一窗口的子控件之间移动时不释放；只有整个窗口失去焦点才释放。
        try:
            focused = root.focus_get()
        except (KeyError, tk.TclError):
            focused = None
        if focused is None:
            release()

    def on_close():
        release()
        root.quit()

    canvas.bind("<ButtonPress-1>", on_press)
    canvas.bind("<B1-Motion>", on_drag)
    canvas.bind("<ButtonRelease-1>", on_release)
    canvas.bind("<Motion>", track)        # 仅记录悬停坐标；按住时的移动由 <B1-Motion> 处理
    root.bind("<FocusOut>", on_focus_out)
    root.protocol("WM_DELETE_WINDOW", on_close)

    def repaint():
        nonlocal photo
        data = frame()
        if not isinstance(data, (bytes, bytearray, memoryview)):
            raise TypeError(
                "frame() 必须返回 bytes 类型的 RGB888 数据，实际为 %s"
                % type(data).__name__
            )
        data = bytes(data)
        if len(data) != expected:
            raise ValueError(
                "frame() 返回 %d 字节，应为 width*height*3=%d 字节（%dx%d RGB888）"
                % (len(data), expected, width, height)
            )
        # PhotoImage 的 -data 直接接收二进制 PPM（P6）字节：Tkinter 把 bytes
        # 作为 Tcl 字节数组传给 Tk，Python 3.9+ 下逐像素原样显示，无需 base64。
        image = tk.PhotoImage(master=root, data=header + data)
        canvas.itemconfigure(image_item, image=image)
        photo = image

    def on_tick():
        nonlocal last_tick, timer_id
        now = time.monotonic()
        elapsed_ms = int((now - last_tick) * 1000.0)
        if elapsed_ms > 0:
            # 只扣掉已推进的整毫秒，余量留到下一次，虚拟时间不漂移。
            last_tick += elapsed_ms / 1000.0
            step(elapsed_ms, x, y, pressed)
        repaint()
        timer_id = root.after(_TICK_MS, on_tick)

    try:
        repaint()                        # 先显示首帧，再进入定时推进
        last_tick = time.monotonic()
        timer_id = root.after(_TICK_MS, on_tick)
        root.mainloop()
    finally:
        # 先取消尚未触发的定时器，避免销毁窗口后 Tk 再执行它并报
        # "invalid command name"；再销毁窗口并释放 Tk 资源。
        if timer_id is not None:
            try:
                root.after_cancel(timer_id)
            except tk.TclError:
                pass
        try:
            root.destroy()
        except tk.TclError:
            pass
    if failure is not None:
        raise failure
