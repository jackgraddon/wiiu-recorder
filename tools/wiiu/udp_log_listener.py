import socket, sys, time
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind(("0.0.0.0", 4405))
with open(sys.argv[1], "ab", buffering=0) as f:
    while True:
        d, a = s.recvfrom(65535)
        f.write(d)
