# methods do not leak into the global namespace; same names in different classes
class A:
    def go(self):
        return "A.go"
class B:
    def go(self):
        return "B.go"
def go():
    return "global go"
print(A().go(), B().go(), go())
try:
    go2 = A.nothing
except AttributeError as e:
    print("AttributeError:", e)
class C:
    def helper(self):
        return 1
try:
    helper()
except NameError as e:
    print("NameError:", e)
