"""An interactive SSH session to the host build on a pty, with the few socket methods the shell tests use
(sendall, recv, settimeout, close). The pty has the given size, which ssh tells the server."""
import fcntl, os, select, signal, socket, struct, subprocess, termios


class SshPty:
    def __init__(self, port, cols=100, rows=30):
        self.master, slave = os.openpty()
        fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))
        self.p = subprocess.Popen(["ssh", "-tt", "-p", str(port), "-o", "UserKnownHostsFile=/dev/null", "-o", "StrictHostKeyChecking=no",
                                   "-o", "LogLevel=ERROR", "-o", "BatchMode=yes", "-o", "PubkeyAuthentication=no", "gc@127.0.0.1"],
                                  stdin=slave, stdout=slave, stderr=slave, close_fds=True, start_new_session=True)
        os.close(slave)
        self.timeout = 0.5

    def settimeout(self, t):
        self.timeout = t

    def sendall(self, data):
        os.write(self.master, data)

    def recv(self, n):
        if not select.select([self.master], [], [], self.timeout)[0]:
            raise socket.timeout
        try:
            return os.read(self.master, n)
        except OSError:
            return b""

    def close(self):
        if self.p.poll() is None:
            self.p.send_signal(signal.SIGTERM)
        self.p.wait(5)
        os.close(self.master)
