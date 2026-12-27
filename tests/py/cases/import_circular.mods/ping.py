print("ping start")
early = "early"
import pong
print("ping sees", pong.name)
late = "late"
def hit(n):
    if n == 0:
        return "done in ping"
    return pong.hit(n - 1)
