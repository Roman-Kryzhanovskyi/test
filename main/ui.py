import socket
import threading
import time
import tkinter as tk
from tkinter import filedialog, messagebox, scrolledtext, ttk


class TcpGrblClientApp:
    def __init__(self, root: tk.Tk):
        self.root = root
        self.root.title("TCP Клієнт / GRBL 1.1 Пульт та Консоль (ESP32)")
        self.root.geometry("940x680")
        self.root.minsize(820, 600)

        self.sock = None
        self.connected = False
        self.sending_file = False
        self.stop_send_flag = False
        self.ok_event = threading.Event()
        self.auto_poll_var = tk.BooleanVar(value=False)
        self.wco = [0.0, 0.0, 0.0]

        self.cmd_history = []
        self.history_idx = 0

        self._build_ui()
        self.root.protocol("WM_DELETE_WINDOW", self.on_close)
        self._poll_timer()

    def _build_ui(self):
        # --- 1. Верхня панель: IP / mDNS, Порт та підключення ---
        top_frame = ttk.Frame(self.root, padding=(6, 6, 6, 4))
        top_frame.pack(side=tk.TOP, fill=tk.X)

        ttk.Label(top_frame, text="IP/mDNS:").pack(side=tk.LEFT)
        self.host_var = tk.StringVar(value="plotter.local")
        self.host_entry = ttk.Entry(top_frame, textvariable=self.host_var, width=18)
        self.host_entry.pack(side=tk.LEFT, padx=(3, 8))
        self.host_entry.bind("<Return>", lambda e: self.toggle_connect())

        ttk.Label(top_frame, text="Порт:").pack(side=tk.LEFT)
        self.port_var = tk.StringVar(value="9101")
        self.port_entry = ttk.Entry(top_frame, textvariable=self.port_var, width=6)
        self.port_entry.pack(side=tk.LEFT, padx=(3, 8))
        self.port_entry.bind("<Return>", lambda e: self.toggle_connect())

        self.btn_connect = ttk.Button(
            top_frame, text="Підключитися", command=self.toggle_connect
        )
        self.btn_connect.pack(side=tk.LEFT, padx=3)

        self.status_var = tk.StringVar(value="Відключено")
        self.status_lbl = ttk.Label(
            top_frame, textvariable=self.status_var, foreground="gray"
        )
        self.status_lbl.pack(side=tk.LEFT, padx=8)

        ttk.Button(top_frame, text="Очистити", command=self.clear_console).pack(
            side=tk.RIGHT
        )

        # --- 2. Панель телеметрії та стану GRBL ---
        tele_frame = ttk.LabelFrame(
            self.root, text="Стан GRBL 1.1 (?)", padding=(6, 4)
        )
        tele_frame.pack(side=tk.TOP, fill=tk.X, padx=6, pady=(0, 4))

        row1 = ttk.Frame(tele_frame)
        row1.pack(fill=tk.X, pady=(0, 3))

        ttk.Label(row1, text="Стан:").pack(side=tk.LEFT)
        self.grbl_state_var = tk.StringVar(value="---")
        self.grbl_state_lbl = ttk.Label(
            row1,
            textvariable=self.grbl_state_var,
            font=("Consolas", 10, "bold"),
            foreground="#444444",
            width=11,
        )
        self.grbl_state_lbl.pack(side=tk.LEFT, padx=(3, 8))

        ttk.Label(row1, text="FS:").pack(side=tk.LEFT)
        self.fs_var = tk.StringVar(value="0 / 0")
        ttk.Label(
            row1, textvariable=self.fs_var, font=("Consolas", 9, "bold"), width=12
        ).pack(side=tk.LEFT, padx=(3, 8))

        ttk.Label(row1, text="Ov:").pack(side=tk.LEFT)
        self.ov_var = tk.StringVar(value="100/100/100%")
        ttk.Label(
            row1, textvariable=self.ov_var, font=("Consolas", 9), width=14
        ).pack(side=tk.LEFT, padx=(3, 8))

        ttk.Label(row1, text="Bf:").pack(side=tk.LEFT)
        self.bf_var = tk.StringVar(value="-/-")
        ttk.Label(row1, textvariable=self.bf_var, font=("Consolas", 9), width=8).pack(
            side=tk.LEFT, padx=(3, 8)
        )

        ttk.Label(row1, text="Pn:").pack(side=tk.LEFT)
        self.pn_var = tk.StringVar(value="-")
        ttk.Label(
            row1,
            textvariable=self.pn_var,
            font=("Consolas", 9, "bold"),
            foreground="#cc5500",
            width=7,
        ).pack(side=tk.LEFT, padx=(3, 6))

        ttk.Checkbutton(
            row1, text="Авто '?' (250 мс)", variable=self.auto_poll_var
        ).pack(side=tk.RIGHT)

        row2 = ttk.Frame(tele_frame)
        row2.pack(fill=tk.X)

        ttk.Label(row2, text="MPos:").pack(side=tk.LEFT)
        self.mpos_x = tk.StringVar(value="0.000")
        self.mpos_y = tk.StringVar(value="0.000")
        self.mpos_z = tk.StringVar(value="0.000")
        for axis, var in [("X:", self.mpos_x), ("Y:", self.mpos_y), ("Z:", self.mpos_z)]:
            ttk.Label(row2, text=axis).pack(side=tk.LEFT, padx=(5, 1))
            ttk.Entry(
                row2, textvariable=var, width=8, state="readonly", font=("Consolas", 9)
            ).pack(side=tk.LEFT)

        ttk.Label(row2, text="  WPos:").pack(side=tk.LEFT, padx=(8, 0))
        self.wpos_x = tk.StringVar(value="0.000")
        self.wpos_y = tk.StringVar(value="0.000")
        self.wpos_z = tk.StringVar(value="0.000")
        for axis, var in [("X:", self.wpos_x), ("Y:", self.wpos_y), ("Z:", self.wpos_z)]:
            ttk.Label(row2, text=axis).pack(side=tk.LEFT, padx=(5, 1))
            ttk.Entry(
                row2, textvariable=var, width=8, state="readonly", font=("Consolas", 9)
            ).pack(side=tk.LEFT)

        # --- 3. Середній блок: Кнопки Realtime/Системні (зліва) + Джоггінг (справа) ---
        mid_frame = ttk.Frame(self.root, padding=(6, 0, 6, 4))
        mid_frame.pack(side=tk.TOP, fill=tk.X)

        left_btns = ttk.Frame(mid_frame)
        left_btns.pack(side=tk.LEFT, fill=tk.BOTH, expand=True, padx=(0, 4))

        # 3a. Realtime команди
        rt_frame = ttk.LabelFrame(
            left_btns, text="Realtime команди (без Enter)", padding=4
        )
        rt_frame.pack(fill=tk.X, pady=(0, 4))

        rt_grid = [
            [
                ("Статус (?)", b"?", "?"),
                ("Пауза (!)", b"!", "! (Feed Hold)"),
                ("Старт (~)", b"~", "~ (Resume)"),
                ("Reset (^X)", b"\x18", "[Ctrl+X Soft Reset]"),
                ("Двері (0x84)", b"\x84", "[0x84 Safety Door]"),
            ],
            [
                ("Feed 100%", b"\x90", "[Feed 100%]"),
                ("Feed +10%", b"\x91", "[Feed +10%]"),
                ("Feed -10%", b"\x92", "[Feed -10%]"),
                ("Feed +1%", b"\x93", "[Feed +1%]"),
                ("Feed -1%", b"\x94", "[Feed -1%]"),
            ],
            [
                ("Rapid 100%", b"\x95", "[Rapid 100%]"),
                ("Rapid 50%", b"\x96", "[Rapid 50%]"),
                ("Rapid 25%", b"\x97", "[Rapid 25%]"),
                ("ШІМ 100%", b"\x99", "[Spindle 100%]"),
                ("ШІМ +/-10%", None, None),
            ],
        ]

        for r_idx, row_items in enumerate(rt_grid):
            for c_idx, (label, raw, desc) in enumerate(row_items):
                if label == "ШІМ +/-10%":
                    sub = ttk.Frame(rt_frame)
                    sub.grid(row=r_idx, column=c_idx, padx=1, pady=1, sticky="ew")
                    ttk.Button(
                        sub,
                        text="Ш+",
                        width=4,
                        command=lambda: self.send_raw(b"\x9a", "[Spindle +10%]"),
                    ).pack(side=tk.LEFT, expand=True, fill=tk.X)
                    ttk.Button(
                        sub,
                        text="Ш-",
                        width=4,
                        command=lambda: self.send_raw(b"\x9b", "[Spindle -10%]"),
                    ).pack(side=tk.LEFT, expand=True, fill=tk.X)
                else:
                    ttk.Button(
                        rt_frame,
                        text=label,
                        width=10,
                        command=lambda r=raw, d=desc: self.send_raw(r, d),
                    ).grid(row=r_idx, column=c_idx, padx=1, pady=1, sticky="ew")

        for c in range(5):
            rt_frame.columnconfigure(c, weight=1)

        # 3b. Системні $-команди
        sys_frame = ttk.LabelFrame(
            left_btns, text="Системні $-команди GRBL", padding=4
        )
        sys_frame.pack(fill=tk.X)

        sys_grid = [
            [
                ("Налашт ($$)", "$$"),
                ("Коорд ($#)", "$#"),
                ("Режими ($G)", "$G"),
                ("Інфо ($I)", "$I"),
                ("Старт ($N)", "$N"),
            ],
            [
                ("Unlock ($X)", "$X"),
                ("Дім ($H)", "$H"),
                ("Check ($C)", "$C"),
                ("Сон ($SLP)", "$SLP"),
                ("Нуль XY", "G92 X0 Y0"),
            ],
        ]

        for r_idx, row_items in enumerate(sys_grid):
            for c_idx, (label, cmd) in enumerate(row_items):
                ttk.Button(
                    sys_frame,
                    text=label,
                    width=10,
                    command=lambda c=cmd: self.send_raw((c + "\n").encode("utf-8"), c),
                ).grid(row=r_idx, column=c_idx, padx=1, pady=1, sticky="ew")

        for c in range(5):
            sys_frame.columnconfigure(c, weight=1)

        # 3c. Панель Джоггінгу (Jogging) справа
        jog_frame = ttk.LabelFrame(
            mid_frame, text="Джоггінг ($J=G91)", padding=4
        )
        jog_frame.pack(side=tk.RIGHT, fill=tk.Y, padx=(4, 0))

        jog_pad = ttk.Frame(jog_frame)
        jog_pad.pack(pady=(0, 4))

        ttk.Button(
            jog_pad, text="↖", width=4, command=lambda: self.send_jog(-1, 1, 0)
        ).grid(row=0, column=0, padx=1, pady=1)
        ttk.Button(
            jog_pad, text="Y+", width=5, command=lambda: self.send_jog(0, 1, 0)
        ).grid(row=0, column=1, padx=1, pady=1)
        ttk.Button(
            jog_pad, text="↗", width=4, command=lambda: self.send_jog(1, 1, 0)
        ).grid(row=0, column=2, padx=1, pady=1)
        ttk.Button(
            jog_pad, text="Z+", width=4, command=lambda: self.send_jog(0, 0, 1)
        ).grid(row=0, column=3, padx=(6, 1), pady=1)

        ttk.Button(
            jog_pad, text="X-", width=4, command=lambda: self.send_jog(-1, 0, 0)
        ).grid(row=1, column=0, padx=1, pady=1)
        ttk.Button(
            jog_pad,
            text="СТОП",
            width=5,
            command=lambda: self.send_raw(b"\x85", "[0x85 Jog Cancel]"),
        ).grid(row=1, column=1, padx=1, pady=1)
        ttk.Button(
            jog_pad, text="X+", width=4, command=lambda: self.send_jog(1, 0, 0)
        ).grid(row=1, column=2, padx=1, pady=1)
        ttk.Button(
            jog_pad,
            text="0 XY",
            width=4,
            command=lambda: self.send_raw(b"G0 X0 Y0\n", "G0 X0 Y0"),
        ).grid(row=1, column=3, padx=(6, 1), pady=1)

        ttk.Button(
            jog_pad, text="↙", width=4, command=lambda: self.send_jog(-1, -1, 0)
        ).grid(row=2, column=0, padx=1, pady=1)
        ttk.Button(
            jog_pad, text="Y-", width=5, command=lambda: self.send_jog(0, -1, 0)
        ).grid(row=2, column=1, padx=1, pady=1)
        ttk.Button(
            jog_pad, text="↘", width=4, command=lambda: self.send_jog(1, -1, 0)
        ).grid(row=2, column=2, padx=1, pady=1)
        ttk.Button(
            jog_pad, text="Z-", width=4, command=lambda: self.send_jog(0, 0, -1)
        ).grid(row=2, column=3, padx=(6, 1), pady=1)

        jog_opts = ttk.Frame(jog_frame)
        jog_opts.pack(fill=tk.X)

        ttk.Label(jog_opts, text="Крок:").grid(row=0, column=0, sticky="w")
        self.jog_step_var = tk.StringVar(value="1.0")
        step_cb = ttk.Combobox(
            jog_opts,
            textvariable=self.jog_step_var,
            values=["0.1", "0.5", "1.0", "5.0", "10.0", "50.0"],
            width=6,
        )
        step_cb.grid(row=0, column=1, padx=2, pady=1)

        ttk.Label(jog_opts, text="F:").grid(row=0, column=2, sticky="w", padx=(4, 0))
        self.jog_feed_var = tk.StringVar(value="1500")
        ttk.Entry(jog_opts, textvariable=self.jog_feed_var, width=6).grid(
            row=0, column=3, padx=2, pady=1
        )

        pen_bar = ttk.Frame(jog_frame)
        pen_bar.pack(fill=tk.X, pady=(3, 0))
        ttk.Button(
            pen_bar,
            text="Перо ВНИЗ (M3)",
            command=lambda: self.send_raw(b"M3 S90\n", "M3 S90"),
        ).pack(side=tk.LEFT, expand=True, fill=tk.X, padx=(0, 1))
        ttk.Button(
            pen_bar,
            text="Перо ВГОРУ (M5)",
            command=lambda: self.send_raw(b"M5\n", "M5"),
        ).pack(side=tk.LEFT, expand=True, fill=tk.X, padx=(1, 0))

        # --- НИЖНІ ПАНЕЛІ ---
        file_frame = ttk.LabelFrame(
            self.root, text="Відправка G-code (.nc) файлу", padding=(6, 4)
        )
        file_frame.pack(side=tk.BOTTOM, fill=tk.X, padx=6, pady=(0, 6))

        self.file_path_var = tk.StringVar(value="Файл не вибрано")
        ttk.Entry(file_frame, textvariable=self.file_path_var, state="readonly").pack(
            side=tk.LEFT, fill=tk.X, expand=True, padx=(0, 6)
        )

        self.wait_ok_var = tk.BooleanVar(value=True)
        ttk.Checkbutton(
            file_frame, text="Чекати 'ok'", variable=self.wait_ok_var
        ).pack(side=tk.LEFT, padx=4)

        ttk.Button(file_frame, text="Обрати...", command=self.choose_file).pack(
            side=tk.LEFT, padx=2
        )
        self.btn_send_file = ttk.Button(
            file_frame, text="Відправити", command=self.start_file_transfer
        )
        self.btn_send_file.pack(side=tk.LEFT, padx=2)
        self.btn_stop_file = ttk.Button(
            file_frame, text="Стоп", command=self.stop_file_transfer, state=tk.DISABLED
        )
        self.btn_stop_file.pack(side=tk.LEFT, padx=2)

        # 5. Панель ручного вводу команд з історією (стрілки Up / Down)
        cmd_frame = ttk.Frame(self.root, padding=(6, 2, 6, 4))
        cmd_frame.pack(side=tk.BOTTOM, fill=tk.X)

        ttk.Label(cmd_frame, text="Команда (↑/↓ історія):").pack(side=tk.LEFT)
        self.cmd_var = tk.StringVar()
        self.cmd_entry = ttk.Entry(cmd_frame, textvariable=self.cmd_var)
        self.cmd_entry.pack(side=tk.LEFT, fill=tk.X, expand=True, padx=6)
        self.cmd_entry.bind("<Return>", lambda e: self.send_manual_cmd())
        self.cmd_entry.bind("<Up>", self.history_prev)
        self.cmd_entry.bind("<Down>", self.history_next)

        ttk.Button(cmd_frame, text="Надіслати", command=self.send_manual_cmd).pack(
            side=tk.LEFT, padx=2
        )

        # --- 4. Консоль логів ---
        console_frame = ttk.Frame(self.root, padding=(6, 0, 6, 2))
        console_frame.pack(side=tk.TOP, fill=tk.BOTH, expand=True)

        self.console = scrolledtext.ScrolledText(
            console_frame,
            wrap=tk.WORD,
            state=tk.DISABLED,
            font=("Consolas", 9),
            height=8,
        )
        self.console.pack(fill=tk.BOTH, expand=True)
        self.console.tag_config("tx", foreground="#0055cc")
        self.console.tag_config("rx", foreground="#007700")
        self.console.tag_config("sys", foreground="#666666")
        self.console.tag_config("err", foreground="#cc0000")

    def history_prev(self, event=None):
        if not self.cmd_history:
            return "break"
        if self.history_idx > 0:
            self.history_idx -= 1
            self.cmd_var.set(self.cmd_history[self.history_idx])
            self.cmd_entry.icursor(tk.END)
        return "break"

    def history_next(self, event=None):
        if not self.cmd_history:
            return "break"
        if self.history_idx < len(self.cmd_history) - 1:
            self.history_idx += 1
            self.cmd_var.set(self.cmd_history[self.history_idx])
            self.cmd_entry.icursor(tk.END)
        else:
            self.history_idx = len(self.cmd_history)
            self.cmd_var.set("")
        return "break"

    def send_jog(self, dx: int, dy: int, dz: int):
        try:
            step = float(self.jog_step_var.get().replace(",", "."))
            feed = float(self.jog_feed_var.get().replace(",", "."))
        except ValueError:
            messagebox.showerror("Помилка", "Крок і подача (F) мають бути числами!")
            return

        parts = ["$J=G91"]
        if dx != 0:
            parts.append(f"X{dx * step:.3f}")
        if dy != 0:
            parts.append(f"Y{dy * step:.3f}")
        if dz != 0:
            parts.append(f"Z{dz * step:.3f}")
        parts.append(f"F{feed:.0f}")

        cmd = " ".join(parts)
        self.send_raw((cmd + "\n").encode("utf-8"), cmd)

    def _poll_timer(self):
        if self.connected and self.auto_poll_var.get():
            self.send_raw(b"?", log_text=None)
        self.root.after(250, self._poll_timer)

    def _parse_grbl_status(self, line: str):
        content = line[1:-1]
        parts = content.split("|")
        if not parts:
            return

        state = parts[0]

        def _update_ui():
            self.grbl_state_var.set(state)
            low_st = state.lower()
            if low_st.startswith("idle"):
                self.grbl_state_lbl.configure(foreground="#008800")
            elif low_st.startswith("run") or low_st.startswith("jog"):
                self.grbl_state_lbl.configure(foreground="#0055cc")
            elif low_st.startswith("hold") or low_st.startswith("door"):
                self.grbl_state_lbl.configure(foreground="#cc7700")
            elif low_st.startswith("alarm"):
                self.grbl_state_lbl.configure(foreground="#cc0000")
            else:
                self.grbl_state_lbl.configure(foreground="#444444")

            has_mpos = False
            has_wpos = False
            m_coords = [0.0, 0.0, 0.0]
            w_coords = [0.0, 0.0, 0.0]
            pin_found = False

            for p in parts[1:]:
                if p.startswith("WCO:"):
                    vals = [float(x) for x in p[4:].split(",")]
                    if len(vals) >= 3:
                        self.wco = vals[:3]
                elif p.startswith("MPos:"):
                    vals = [float(x) for x in p[5:].split(",")]
                    if len(vals) >= 3:
                        m_coords = vals[:3]
                        has_mpos = True
                elif p.startswith("WPos:"):
                    vals = [float(x) for x in p[5:].split(",")]
                    if len(vals) >= 3:
                        w_coords = vals[:3]
                        has_wpos = True
                elif p.startswith("FS:"):
                    vals = p[3:].split(",")
                    if len(vals) >= 2:
                        self.fs_var.set(f"{vals[0]} / {vals[1]}")
                elif p.startswith("F:"):
                    self.fs_var.set(f"{p[2:]} / -")
                elif p.startswith("Ov:"):
                    vals = p[3:].split(",")
                    if len(vals) >= 3:
                        self.ov_var.set(f"{vals[0]}/{vals[1]}/{vals[2]}%")
                elif p.startswith("Bf:"):
                    vals = p[3:].split(",")
                    if len(vals) >= 2:
                        self.bf_var.set(f"{vals[0]}/{vals[1]}")
                elif p.startswith("Pn:"):
                    self.pn_var.set(p[3:])
                    pin_found = True

            if not pin_found:
                self.pn_var.set("-")

            if has_mpos:
                self.mpos_x.set(f"{m_coords[0]:.3f}")
                self.mpos_y.set(f"{m_coords[1]:.3f}")
                self.mpos_z.set(f"{m_coords[2]:.3f}")
                if not has_wpos:
                    w_coords = [m_coords[i] - self.wco[i] for i in range(3)]
                    self.wpos_x.set(f"{w_coords[0]:.3f}")
                    self.wpos_y.set(f"{w_coords[1]:.3f}")
                    self.wpos_z.set(f"{w_coords[2]:.3f}")

            if has_wpos:
                self.wpos_x.set(f"{w_coords[0]:.3f}")
                self.wpos_y.set(f"{w_coords[1]:.3f}")
                self.wpos_z.set(f"{w_coords[2]:.3f}")
                if not has_mpos:
                    m_coords = [w_coords[i] + self.wco[i] for i in range(3)]
                    self.mpos_x.set(f"{m_coords[0]:.3f}")
                    self.mpos_y.set(f"{m_coords[1]:.3f}")
                    self.mpos_z.set(f"{m_coords[2]:.3f}")

        self.root.after(0, _update_ui)

    def log(self, text: str, tag: str = "sys"):
        def _append():
            self.console.configure(state=tk.NORMAL)
            self.console.insert(tk.END, text + "\n", tag)
            self.console.see(tk.END)
            self.console.configure(state=tk.DISABLED)

        self.root.after(0, _append)

    def clear_console(self):
        self.console.configure(state=tk.NORMAL)
        self.console.delete("1.0", tk.END)
        self.console.configure(state=tk.DISABLED)

    def toggle_connect(self):
        if not self.connected:
            host = self.host_var.get().strip()
            port_str = self.port_var.get().strip()
            if not host:
                messagebox.showwarning(
                    "Увага", "Вкажіть IP-адресу або mDNS-ім'я сервера!"
                )
                return
            try:
                port = int(port_str)
            except ValueError:
                messagebox.showerror("Помилка", "Порт має бути цілим числом!")
                return

            self.btn_connect.configure(state=tk.DISABLED)
            self.status_var.set(f"Підключення до {host}:{port}...")
            self.log(f"[SYS] Пошук і підключення до {host}:{port}...", "sys")
            threading.Thread(
                target=self._connect_worker, args=(host, port), daemon=True
            ).start()
        else:
            self.disconnect()

    def _connect_worker(self, host: str, port: int):
        try:
            sock = socket.create_connection((host, port), timeout=5.0)
            sock.settimeout(None)
            sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)

            peer_ip = sock.getpeername()[0]
            self.sock = sock
            self.connected = True

            def _on_ok():
                self.btn_connect.configure(text="Відключитися", state=tk.NORMAL)
                self.host_entry.configure(state=tk.DISABLED)
                self.port_entry.configure(state=tk.DISABLED)
                self.status_var.set(f"{host} ({peer_ip}:{port})")
                self.status_lbl.configure(foreground="green")

            self.root.after(0, _on_ok)
            self.log(f"[SYS] Успішно підключено до {host} [{peer_ip}:{port}]", "sys")
            self._rx_loop(sock)
        except Exception as e:
            self.log(f"[ERR] Не вдалося підключитися до {host}:{port} -> {e}", "err")

            def _on_fail():
                self.btn_connect.configure(text="Підключитися", state=tk.NORMAL)
                self.status_var.set("Помилка підключення")
                self.status_lbl.configure(foreground="red")

            self.root.after(0, _on_fail)

    def disconnect(self):
        self.connected = False
        self.stop_send_flag = True
        self.ok_event.set()
        if self.sock:
            try:
                self.sock.shutdown(socket.SHUT_RDWR)
            except Exception:
                pass
            try:
                self.sock.close()
            except Exception:
                pass
            self.sock = None

        def _ui_reset():
            self.btn_connect.configure(text="Підключитися", state=tk.NORMAL)
            self.host_entry.configure(state=tk.NORMAL)
            self.port_entry.configure(state=tk.NORMAL)
            self.status_var.set("Відключено")
            self.status_lbl.configure(foreground="gray")
            self.grbl_state_var.set("---")
            self.grbl_state_lbl.configure(foreground="#444444")

        self.root.after(0, _ui_reset)
        self.log("[SYS] З'єднання закрито", "sys")

    def _rx_loop(self, sock: socket.socket):
        rx_buffer = ""
        try:
            while self.connected:
                data = sock.recv(1024)
                if not data:
                    break
                text = data.decode("utf-8", errors="replace")
                rx_buffer += text
                while "\n" in rx_buffer:
                    line, rx_buffer = rx_buffer.split("\n", 1)
                    clean_line = line.strip("\r")
                    if not clean_line:
                        continue

                    if clean_line.startswith("<") and clean_line.endswith(">"):
                        self._parse_grbl_status(clean_line)
                        if not self.auto_poll_var.get():
                            self.log(f"<< {clean_line}", "rx")
                    else:
                        self.log(f"<< {clean_line}", "rx")

                    low = clean_line.lower()
                    if low == "ok" or low.startswith("error:"):
                        self.ok_event.set()
        except Exception as e:
            if self.connected:
                self.log(f"[ERR] Втрачено зв'язок: {e}", "err")
        finally:
            if self.connected:
                self.disconnect()

    def send_raw(self, payload: bytes, log_text: str | None = None):
        if not self.connected or not self.sock:
            if log_text is not None:
                self.log("[ERR] Спочатку підключіться до сервера!", "err")
            return False
        try:
            self.sock.sendall(payload)
            if log_text:
                self.log(f">> {log_text}", "tx")
            return True
        except Exception as e:
            self.log(f"[ERR] Помилка відправки: {e}", "err")
            self.disconnect()
            return False

    def send_manual_cmd(self):
        cmd = self.cmd_var.get().strip()
        if not cmd:
            return
        if not self.cmd_history or self.cmd_history[-1] != cmd:
            self.cmd_history.append(cmd)
        self.history_idx = len(self.cmd_history)

        if self.send_raw((cmd + "\n").encode("utf-8"), cmd):
            self.cmd_var.set("")

    def choose_file(self):
        path = filedialog.askopenfilename(
            title="Виберіть G-code (.nc) файл",
            filetypes=[
                ("G-code файли", "*.nc *.gcode *.ngc *.tap *.txt"),
                ("Усі файли", "*.*"),
            ],
        )
        if path:
            self.file_path_var.set(path)

    def start_file_transfer(self):
        path = self.file_path_var.get()
        if not path or path == "Файл не вибрано":
            messagebox.showwarning("Увага", "Спочатку виберіть файл!")
            return
        if not self.connected:
            messagebox.showwarning("Увага", "Спочатку підключіться до сервера!")
            return
        if self.sending_file:
            return

        self.sending_file = True
        self.stop_send_flag = False
        self.btn_send_file.configure(state=tk.DISABLED)
        self.btn_stop_file.configure(state=tk.NORMAL)
        threading.Thread(
            target=self._send_file_worker, args=(path,), daemon=True
        ).start()

    def stop_file_transfer(self):
        self.stop_send_flag = True
        self.ok_event.set()

    def _send_file_worker(self, path: str):
        try:
            with open(path, "r", encoding="utf-8", errors="replace") as f:
                lines = f.readlines()

            total = len(lines)
            self.log(f"[SYS] Початок передачі файлу ({total} рядків)...", "sys")

            for idx, raw_line in enumerate(lines, start=1):
                if self.stop_send_flag or not self.connected:
                    self.log("[SYS] Передачу зупинено.", "err")
                    break

                line = raw_line.strip()
                if not line:
                    continue

                self.ok_event.clear()
                if not self.send_raw(
                    (line + "\n").encode("utf-8"), f"[{idx}/{total}] {line}"
                ):
                    break

                if self.wait_ok_var.get():
                    if not self.ok_event.wait(timeout=30.0):
                        self.log(f"[ERR] Таймаут очікування 'ok' на рядку {idx}", "err")
                        break
                else:
                    time.sleep(0.01)
            else:
                self.log("[SYS] Передачу файлу успішно завершено!", "sys")
        except Exception as e:
            self.log(f"[ERR] Помилка файлу: {e}", "err")
        finally:
            self.sending_file = False
            self.root.after(0, lambda: self.btn_send_file.configure(state=tk.NORMAL))
            self.root.after(0, lambda: self.btn_stop_file.configure(state=tk.DISABLED))

    def on_close(self):
        self.disconnect()
        self.root.destroy()


if __name__ == "__main__":
    root = tk.Tk()
    app = TcpGrblClientApp(root)
    root.mainloop()
