"""Tamagochi Admin: levanta Ollama, el servidor puente y el túnel, y administra enlaces.
Solo usa la librería estándar de Python (3.8+). Ejecutar: python tamagochi_admin.py
"""
import tkinter as tk
from tkinter import ttk, messagebox
import sqlite3, secrets, json, threading, subprocess, re, socket, time, os, shutil, urllib.request
from http.server import ThreadingHTTPServer, BaseHTTPRequestHandler
from urllib.parse import urlparse, parse_qs

DB, OLLAMA, PORT = "enlaces.db", "http://127.0.0.1:11434", 8080
PROMPT = ("Eres una mascota virtual tipo tamagochi. Responde SIEMPRE en español, "
          "maximo 12 palabras, sin emojis ni saltos de linea, con personalidad tierna.")
CFG = {"model": "llama3.2:1b", "stt": "base"}  # stt: tiny / base / small (más grande = más preciso)
NOWIN = 0x08000000 if os.name == "nt" else 0  # oculta consolas en Windows


def q(sql, a=()):
    c = sqlite3.connect(DB)
    c.row_factory = sqlite3.Row
    try:
        r = c.execute(sql, a).fetchall()
        c.commit()
        return r
    finally:
        c.close()


def init_db():
    q("create table if not exists links(id integer primary key, name text, token text unique,"
      " created text, uses integer default 0, last text default '-')")
    q("create table if not exists cfg(k text primary key, v text)")
    r = q("select v from cfg where k='model'")
    if r:
        CFG["model"] = r[0]["v"]


def find_cloudflared():
    """Lo busca en el PATH y en las carpetas típicas de instalación en Windows."""
    p = shutil.which("cloudflared")
    if p:
        return p
    for var, sub in (("ProgramFiles(x86)", "cloudflared"), ("ProgramFiles", "cloudflared"),
                     ("LOCALAPPDATA", r"Microsoft\WinGet\Links")):
        base = os.environ.get(var)
        if base:
            c = os.path.join(base, sub, "cloudflared.exe")
            if os.path.isfile(c):
                return c
    return None


def lan_ip():
    try:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.connect(("8.8.8.8", 80))
        return s.getsockname()[0]
    except Exception:
        return "127.0.0.1"


def ollama_alive():
    try:
        urllib.request.urlopen(OLLAMA + "/api/tags", timeout=0.6)
        return True
    except Exception:
        return False


def ask(prompt, model=None):
    def llamar(extra):
        body = json.dumps({"model": model or CFG["model"], "system": PROMPT, "prompt": prompt,
                           "stream": False, **extra}).encode()
        req = urllib.request.Request(OLLAMA + "/api/generate", body, {"Content-Type": "application/json"})
        with urllib.request.urlopen(req, timeout=120) as f:
            return " ".join(json.load(f)["response"].split())[:200]

    r = llamar({"options": {"num_predict": 48}})
    if not r:  # los modelos que "piensan" gastan los tokens razonando y responden vacío
        r = llamar({"think": False, "options": {"num_predict": 120}})
    if not r:
        raise RuntimeError(f"el modelo {model or CFG['model']} respondió vacío; prueba con otro (ej. llama3.2:1b)")
    return r


_stt = {"m": None}
_stt_lock = threading.RLock()


def modelo_stt():
    with _stt_lock:
        if _stt["m"] is None:
            try:
                from faster_whisper import WhisperModel
            except ImportError:
                raise RuntimeError("falta instalar: pip install faster-whisper")
            _stt["m"] = WhisperModel(CFG["stt"], device="cpu", compute_type="int8")
        return _stt["m"]


def transcribir(datos, hz=None):
    """Audio -> texto en español (Whisper local).
    hz=None: WAV de 16 bits (navegador). hz=N: µ-law de 8 bits crudo a N Hz (ESP32)."""
    import io, wave
    with _stt_lock:
        modelo = modelo_stt()
        import numpy as np
        if hz is None:
            with wave.open(io.BytesIO(datos)) as w:
                hz, raw = w.getframerate(), w.readframes(w.getnframes())
            x = np.frombuffer(raw, np.int16).astype(np.float32) / 32768
        else:  # G.711 µ-law
            u = ~np.frombuffer(datos, np.uint8)
            t = (((u & 15).astype(np.int32) << 3) + 0x84) << ((u >> 4) & 7).astype(np.int32)
            x = np.where(u & 0x80, 0x84 - t, t - 0x84).astype(np.float32) / 32768
        if len(x) < 2:
            return ""
        if hz != 16000:  # Whisper trabaja a 16 kHz
            x = np.interp(np.linspace(0, len(x) - 1, int(len(x) * 16000 / hz)),
                          np.arange(len(x)), x).astype(np.float32)
        pico = float(np.abs(x).max())
        if 0.001 < pico < 0.5:  # sube el volumen del audio bajito
            x = x * (0.7 / pico)
        segs, _ = modelo.transcribe(x, language="es", beam_size=1, vad_filter=True)
        return " ".join(g.text.strip() for g in segs).strip()


VOZ = {"info": ""}  # "nombre|cultura" de la voz que se usó


def sintetizar(texto):
    """Texto -> PCM crudo 16 bits, mono, 22050 Hz, con la voz de Windows (System.Speech)."""
    import tempfile, wave
    if os.name != "nt":
        raise RuntimeError("la voz integrada solo funciona en Windows")
    with tempfile.TemporaryDirectory() as d:
        f = os.path.join(d, "v.wav")
        ps = ("Add-Type -AssemblyName System.Speech;"
              "$s=New-Object System.Speech.Synthesis.SpeechSynthesizer;"
              "foreach($c in 'es-MX','es-ES','es-US'){try{$s.SelectVoiceByHints('NotSet','NotSet',0,"
              "[Globalization.CultureInfo]$c);break}catch{}};"
              "$a=New-Object System.Speech.AudioFormat.SpeechAudioFormatInfo(22050,"
              "[System.Speech.AudioFormat.AudioBitsPerSample]::Sixteen,"
              "[System.Speech.AudioFormat.AudioChannel]::Mono);"
              f"$s.SetOutputToWaveFile('{f}',$a);$s.Speak($env:TTS_TEXTO);"
              "Write-Output ($s.Voice.Name+'|'+$s.Voice.Culture.Name);$s.Dispose()")
        r = subprocess.run(["powershell", "-NoProfile", "-Command", ps], timeout=40,
                           env={**os.environ, "TTS_TEXTO": texto}, creationflags=NOWIN,
                           capture_output=True, text=True, encoding="utf-8", errors="replace")
        if r.returncode:
            raise RuntimeError(((r.stderr or "").strip().splitlines() or ["PowerShell falló"])[0][:150])
        salida = (r.stdout or "").strip().splitlines()
        VOZ["info"] = salida[-1] if salida else ""
        with wave.open(f) as w:
            if w.getframerate() != 22050 or w.getnchannels() != 1:
                raise RuntimeError("formato de voz inesperado")
            return w.readframes(w.getnframes())


CHAT_HTML = r"""<!doctype html>
<html lang="es"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Tamagochi Chat</title>
<style>
:root{--bg:#0f1117;--card:#1c2030;--line:#2a2f40;--tx:#e8e9ed;--dim:#9094a6;--ac:#6c5ce7}
*{box-sizing:border-box}
html,body{height:100%;margin:0}
body{background:var(--bg);color:var(--tx);font:15px system-ui,sans-serif;height:100dvh;display:flex;flex-direction:column;max-width:820px;margin:0 auto;padding:12px;gap:10px}
header{display:flex;gap:8px;align-items:center}
h1{font-size:18px;margin:0;color:var(--ac);letter-spacing:3px;flex:1}
select,textarea,button{background:var(--card);color:var(--tx);border:1px solid var(--line);border-radius:8px;padding:8px 10px;font:inherit}
#chat{flex:1;min-height:0;overflow-y:auto;background:var(--card);border:1px solid var(--line);border-radius:12px;padding:12px;display:flex;flex-direction:column;gap:8px}
.m{max-width:85%;padding:8px 12px;border-radius:12px;white-space:pre-wrap;overflow-wrap:anywhere}
.user{align-self:flex-end;background:var(--ac)}
.bot{align-self:flex-start;background:var(--bg);border:1px solid var(--line)}
.wait{color:var(--dim);font-style:italic}
.err{align-self:center;color:#ff8a8a;border:1px solid #5a2c2c;background:#2a1717}
.row{display:flex;gap:8px}
textarea{flex:1;resize:none;height:46px}
button.p{background:var(--ac);border:0;font-weight:600}
button:disabled{opacity:.5}
</style></head><body>
<header><h1>TAMAGOCHI</h1><select id="model"></select><button id="clr">Nuevo chat</button></header>
<div id="chat"></div>
<div class="row"><textarea id="inp" placeholder="Escribe un mensaje…"></textarea><button class="p" id="send">Enviar</button></div>
<script>
const api = '/t/' + location.pathname.split('/').pop();
const $ = id => document.getElementById(id);
let hist = [], busy = false;
function add(cls, text){
  const d = document.createElement('div');
  d.className = 'm ' + cls; d.textContent = text;
  $('chat').appendChild(d); $('chat').scrollTop = 1e9; return d;
}
async function init(){
  try{
    const r = await fetch(api + '/models');
    const d = await r.json().catch(() => ({}));
    if(!r.ok) throw new Error(d.error || ('HTTP ' + r.status));
    d.models.forEach(m => { const o = document.createElement('option'); o.value = o.textContent = m; $('model').appendChild(o); });
    if(d.models.includes(d.default)) $('model').value = d.default;
    if(!d.models.length) add('err', 'No hay modelos instalados en Ollama.');
  }catch(e){ add('err', 'No pude cargar los modelos: ' + e.message); }
}
async function send(){
  const t = $('inp').value.trim();
  if(!t || busy || !$('model').value) return;
  busy = true; $('send').disabled = true; $('inp').value = '';
  add('user', t); hist.push({role: 'user', content: t});
  const w = add('bot wait', 'Pensando…');
  try{
    const r = await fetch(api + '/chat', {method: 'POST', headers: {'Content-Type': 'application/json'},
      body: JSON.stringify({model: $('model').value, messages: hist})});
    const d = await r.json().catch(() => ({}));
    if(!r.ok) throw new Error(d.error || ('HTTP ' + r.status));
    w.textContent = d.reply; w.className = 'm bot'; hist.push({role: 'assistant', content: d.reply});
  }catch(e){ w.textContent = 'Error: ' + e.message; w.className = 'm err'; hist.pop(); }
  busy = false; $('send').disabled = false; $('inp').focus();
}
$('send').onclick = send;
$('inp').onkeydown = e => { if(e.key === 'Enter' && !e.shiftKey){ e.preventDefault(); send(); } };
$('clr').onclick = () => { hist = []; $('chat').innerHTML = ''; };
init();
</script></body></html>"""


class Handler(BaseHTTPRequestHandler):
    logf = staticmethod(lambda m: None)

    def log_message(self, *a):
        pass

    def reply(self, code, text, ctype="text/plain; charset=utf-8"):
        b = text if isinstance(text, bytes) else text.encode()
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(b)))
        self.send_header("Access-Control-Allow-Origin", "*")
        self.end_headers()
        self.wfile.write(b)

    def salida(self, oido, out, tts):
        """Respuesta para el ESP32: línea 1 = lo que oyó, línea 2 = respuesta, luego el audio (si tts)."""
        cuerpo = (oido.replace("\n", " ") + "\n" + out + "\n").encode()
        if tts:
            try:
                cuerpo += sintetizar(out)
            except Exception as e:
                Handler.logf(f"Voz (TTS) falló: {e}")
        self.reply(200, cuerpo, "application/octet-stream")

    def jerr(self, e):
        self.reply(500, json.dumps({"error": f"ollama: {str(e)[:150]}"}), "application/json")

    def link(self, token):
        r = q("select id,name from links where token=?", (token,))
        return r[0] if r else None

    def touch(self, row):
        q("update links set uses=uses+1,last=? where id=?", (time.strftime("%H:%M:%S %d/%m"), row["id"]))

    def do_OPTIONS(self):  # permiso CORS para páginas que llamen directo
        self.send_response(204)
        self.send_header("Access-Control-Allow-Origin", "*")
        self.send_header("Access-Control-Allow-Methods", "GET, POST, OPTIONS")
        self.send_header("Access-Control-Allow-Headers", "*")
        self.end_headers()

    def do_GET(self):
        u = urlparse(self.path)
        p = u.path.strip("/").split("/")
        row = self.link(p[1]) if len(p) >= 2 and p[0] in ("t", "chat") else None
        if not row:
            return self.reply(403, "enlace invalido")
        if p[0] == "chat" and len(p) == 2:  # página web de chat
            return self.reply(200, CHAT_HTML, "text/html; charset=utf-8")
        if p[0] == "t" and p[2:] == ["models"]:
            try:
                d = json.load(urllib.request.urlopen(OLLAMA + "/api/tags", timeout=5))
                return self.reply(200, json.dumps({"models": [m["name"] for m in d["models"]],
                                                   "default": CFG["model"]}), "application/json")
            except Exception as e:
                return self.jerr(e)
        if p[0] != "t" or len(p) != 2:
            return self.reply(404, "no")
        # endpoint corto para el Arduino
        a = {k: v[0] for k, v in parse_qs(u.query).items()}
        msg = a.pop("msg", "hola")
        tts = a.pop("tts", "0") == "1"
        modelo = a.pop("model", None)
        estado = ", ".join(f"{k}={v}" for k, v in a.items())
        prompt = (f"Estado: {estado}\n" if estado else "") + f"El dueño dice: {msg}"
        try:
            out = ask(prompt, modelo)
        except Exception as e:
            Handler.logf(f"[{row['name']}] error: {e}")
            return self.reply(500, f"error de ollama: {str(e)[:150]}")
        self.touch(row)
        Handler.logf(f"[{row['name']}] {msg} -> {out}")
        if tts:
            return self.salida(msg, out, True)
        self.reply(200, out)

    def do_POST(self):
        p = urlparse(self.path).path.strip("/").split("/")
        row = self.link(p[1]) if len(p) == 3 and p[0] == "t" and p[2] in ("chat", "audio") else None
        if not row:
            return self.reply(404, "no")
        if p[2] == "audio":  # el ESP32 manda un WAV: respuesta = "lo que oí\nrespuesta"
            try:
                qs = parse_qs(urlparse(self.path).query)
                datos = self.rfile.read(int(self.headers.get("Content-Length", 0)))
                # ESP32: µ-law de 8 bits crudo (Content-Type audio/basic, ?rate=Hz). Navegador: WAV.
                esp = self.headers.get("Content-Type", "").startswith("audio/basic")
                hz = int(qs.get("rate", ["8000"])[0]) if esp else None
                Handler.logf(f"[{row['name']}] audio recibido: {len(datos) // 1024} KB" + (f" a {hz} Hz" if hz else ""))
                oido = " ".join(transcribir(datos, hz).split())
                if not oido:
                    return self.reply(422, "No entendí lo que dijiste")
                out = ask(f"El dueño dice: {oido}", qs.get("model", [None])[0])
            except Exception as e:
                Handler.logf(f"[{row['name']}] voz error: {e}")
                return self.reply(500, f"error: {str(e)[:150]}")
            self.touch(row)
            Handler.logf(f"[{row['name']}] voz: {oido} -> {out}")
            return self.salida(oido, out, qs.get("tts") == ["1"])
        try:
            d = json.loads(self.rfile.read(int(self.headers.get("Content-Length", 0))))
            msgs = [{"role": m["role"], "content": str(m["content"])} for m in d["messages"][-20:]
                    if m.get("role") in ("user", "assistant")]
            msgs.insert(0, {"role": "system", "content": "Responde en español, de forma clara y amable."})
            body = json.dumps({"model": d["model"], "messages": msgs, "stream": False}).encode()
            req = urllib.request.Request(OLLAMA + "/api/chat", body, {"Content-Type": "application/json"})
            with urllib.request.urlopen(req, timeout=90) as f:
                out = json.load(f)["message"]["content"].strip()
        except Exception as e:
            Handler.logf(f"[{row['name']}] chat error: {e}")
            return self.jerr(e)
        self.touch(row)
        Handler.logf(f"[{row['name']}] chat ({d['model']}): {msgs[-1]['content'][:60]}")
        self.reply(200, json.dumps({"reply": out}), "application/json")


class App:
    def __init__(s):
        s.r = r = tk.Tk()
        r.title("Tamagochi Admin")
        r.geometry("820x600")
        s.ol = s.srv = s.tun = None
        s.base = tk.StringVar(value=f"http://{lan_ip()}:{PORT}")
        s.model = tk.StringVar(value=CFG["model"])
        s.name = tk.StringVar()
        s.status = tk.StringVar()
        Handler.logf = s.log

        top = ttk.LabelFrame(r, text="Servicios")
        top.pack(fill="x", padx=10, pady=6)
        ttk.Button(top, text="▶ Iniciar todo", command=s.start_all).grid(row=0, column=0, padx=6, pady=6)
        ttk.Button(top, text="■ Detener todo", command=s.stop_all).grid(row=0, column=1, padx=6)
        ttk.Button(top, text="Solo túnel", command=s.start_tunnel).grid(row=0, column=2, padx=6)
        ttk.Label(top, textvariable=s.status).grid(row=0, column=3, padx=12)
        ttk.Label(top, text="Modelo:").grid(row=1, column=0, sticky="e")
        s.cb = ttk.Combobox(top, textvariable=s.model, width=24, state="readonly", postcommand=s.load_models)
        s.cb.grid(row=1, column=1, columnspan=2, sticky="w", pady=4)
        ttk.Button(top, text="Actualizar lista", command=s.load_models).grid(row=1, column=3, sticky="w")
        ttk.Label(top, text="URL base:").grid(row=2, column=0, sticky="e")
        ttk.Entry(top, textvariable=s.base, width=52).grid(row=2, column=1, columnspan=3, sticky="w", pady=4)
        s.model.trace_add("write", s.save_model)

        mid = ttk.LabelFrame(r, text="Enlaces (uno por Arduino)")
        mid.pack(fill="both", expand=True, padx=10, pady=6)
        row = ttk.Frame(mid)
        row.pack(fill="x", padx=6, pady=6)
        ttk.Entry(row, textvariable=s.name, width=26).pack(side="left")
        ttk.Button(row, text="Generar enlace", command=s.add_link).pack(side="left", padx=6)
        ttk.Button(row, text="Copiar enlace Arduino", command=s.copy_link).pack(side="left")
        ttk.Button(row, text="Copiar enlace de chat", command=s.copy_chat).pack(side="left", padx=6)
        ttk.Button(row, text="Eliminar", command=s.del_link).pack(side="left", padx=6)
        ttk.Label(mid, foreground="gray", text="Arduino/ESP32 y página de prueba: enlace Arduino.   "
                  "Conversar desde el navegador: enlace de chat.").pack(anchor="w", padx=8)
        cols = ("name", "url", "uses", "last")
        s.tv = ttk.Treeview(mid, columns=cols, show="headings", height=8)
        for c, t, w in zip(cols, ("Nombre", "Enlace", "Usos", "Último uso"), (120, 420, 50, 120)):
            s.tv.heading(c, text=t)
            s.tv.column(c, width=w)
        s.tv.pack(fill="both", expand=True, padx=6, pady=(0, 6))

        s.logbox = tk.Text(r, height=8, state="disabled")
        s.logbox.pack(fill="x", padx=10, pady=(0, 10))
        r.protocol("WM_DELETE_WINDOW", lambda: (s.stop_all(), r.destroy()))
        s.tick()
        s.load_models()

    def log(self, m):
        def w():
            self.logbox.config(state="normal")
            self.logbox.insert("end", time.strftime("%H:%M:%S ") + m + "\n")
            self.logbox.see("end")
            self.logbox.config(state="disabled")
        self.r.after(0, w)

    def save_model(self, *a):
        CFG["model"] = self.model.get()
        q("insert or replace into cfg values('model',?)", (CFG["model"],))

    def load_models(self):
        try:
            d = json.load(urllib.request.urlopen(OLLAMA + "/api/tags", timeout=2))
            names = [m["name"] for m in d["models"]]
            self.cb["values"] = names
            if names and self.model.get() not in names:
                self.model.set(names[0])
                self.log(f"Modelo no instalado; usando {names[0]}")
        except Exception:
            self.cb["values"] = []

    # ---- servicios ----
    def start_ollama(self):
        if ollama_alive():
            self.load_models()
            return self.log("Ollama ya estaba corriendo")
        try:
            self.ol = subprocess.Popen(["ollama", "serve"], stdout=subprocess.DEVNULL,
                                       stderr=subprocess.DEVNULL, creationflags=NOWIN)
            self.log("Ollama iniciado")
            self.r.after(2500, self.load_models)
        except FileNotFoundError:
            messagebox.showerror("Ollama", "No encuentro 'ollama'. Instálalo desde ollama.com")

    def start_server(self):
        if self.srv:
            return
        try:
            self.srv = ThreadingHTTPServer(("0.0.0.0", PORT), Handler)
        except OSError as e:
            return messagebox.showerror("Servidor", f"Puerto {PORT} ocupado: {e}")
        threading.Thread(target=self.srv.serve_forever, daemon=True).start()
        self.log(f"Servidor escuchando en el puerto {PORT}")

        def pre():
            try:
                modelo_stt()
                self.log("Voz a texto (Whisper) lista")
            except Exception as e:
                self.log(f"Voz a texto no disponible: {e}")
            try:
                sintetizar("Hola")
                nom, _, cul = VOZ["info"].partition("|")
                self.log(f"Voz de respuesta: {nom} ({cul})"
                         + ("" if cul.startswith("es") else "  <- NO es español: instala el idioma Español en Windows"))
            except Exception as e:
                self.log(f"Voz de respuesta no disponible: {e}")
        threading.Thread(target=pre, daemon=True).start()

    def start_tunnel(self):
        if self.tun and self.tun.poll() is None:
            return
        try:
            self.tun = subprocess.Popen(
                [find_cloudflared() or "cloudflared", "tunnel", "--no-autoupdate", "--protocol", "http2",
                 "--url", f"http://127.0.0.1:{PORT}"],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                encoding="utf-8", errors="replace", creationflags=NOWIN)
        except FileNotFoundError:
            return messagebox.showwarning("Túnel", "No encuentro 'cloudflared'.\nSin él solo funciona en tu WiFi "
                                          "(URL de red local). Instálalo para acceso desde internet.")
        self.log("Creando túnel...")

        p = self.tun

        def read():
            for line in p.stdout:
                line = line.strip()
                if not line:
                    continue
                self.log("cloudflared: " + line[:180])
                m = re.search(r"https://(?!api\.)[\w-]+\.trycloudflare\.com", line)
                if m:
                    u = m.group(0)
                    self.r.after(0, lambda u=u: self.base.set(u))
                    self.log("Túnel listo: " + u)
            self.log(f"El túnel se cerró (código {p.wait()})")
        threading.Thread(target=read, daemon=True).start()

    def start_all(self):
        self.start_ollama()
        self.start_server()
        if find_cloudflared():
            self.start_tunnel()
        else:
            self.log("Sin cloudflared: modo red local (WiFi de tu casa)")

    def stop_all(self):
        if self.srv:
            threading.Thread(target=self.srv.shutdown, daemon=True).start()
            self.srv = None
        for p in (self.tun, self.ol):
            if p and p.poll() is None:
                p.terminate()
        self.tun = self.ol = None
        self.log("Servicios detenidos")

    # ---- enlaces ----
    def add_link(self):
        n = self.name.get().strip() or f"arduino-{int(time.time()) % 10000}"
        q("insert into links(name,token,created) values(?,?,?)", (n, secrets.token_urlsafe(12), time.strftime("%Y-%m-%d")))
        self.name.set("")
        self.refresh()

    def sel(self):
        s = self.tv.selection()
        return int(s[0]) if s else None

    def copy_link(self):
        i = self.sel()
        if i is None:
            return
        url = self.tv.item(str(i))["values"][1]
        self.r.clipboard_clear()
        self.r.clipboard_append(url)
        self.log("Enlace del Arduino copiado")

    def copy_chat(self):
        i = self.sel()
        if i is None:
            return
        url = self.tv.item(str(i))["values"][1].replace("/t/", "/chat/", 1)
        self.r.clipboard_clear()
        self.r.clipboard_append(url)
        self.log("Enlace del chat copiado")

    def del_link(self):
        i = self.sel()
        if i is not None and messagebox.askyesno("Eliminar", "¿Borrar este enlace? Ese Arduino dejará de funcionar."):
            q("delete from links where id=?", (i,))
            self.refresh()

    def refresh(self):
        keep = self.tv.selection()
        self.tv.delete(*self.tv.get_children())
        b = self.base.get().rstrip("/")
        for r in q("select * from links order by id"):
            self.tv.insert("", "end", iid=str(r["id"]), values=(r["name"], f"{b}/t/{r['token']}", r["uses"], r["last"]))
        for k in keep:
            if self.tv.exists(k):
                self.tv.selection_set(k)

    def tick(self):
        t = bool(self.tun and self.tun.poll() is None)
        vivo = ollama_alive()
        if vivo and not self.cb["values"]:
            self.load_models()  # Ollama arrancó después que el panel: carga la lista sola
        self.status.set(f"Ollama: {'✅' if vivo else '❌'}   Servidor: {'✅' if self.srv else '❌'}   Túnel: {'✅' if t else '❌'}")
        self.refresh()
        self.r.after(3000, self.tick)


if __name__ == "__main__":
    init_db()
    App().r.mainloop()