print("pong start")
import ping
name = "pong " + ping.early
try:
    ping.late
except AttributeError as e:
    print(e)
try:
    from ping import hit
except ImportError as e:
    print(e)
def hit(n):
    if n == 0:
        return "done in pong"
    return ping.hit(n - 1)
