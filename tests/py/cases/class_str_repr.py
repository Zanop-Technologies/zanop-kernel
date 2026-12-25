# __str__ and __repr__ in print, str(), f-strings, format(), containers
class Money:
    def __init__(self, cents):
        self.cents = cents
    def __str__(self):
        return "$" + str(self.cents // 100) + "." + str(self.cents % 100)
    def __repr__(self):
        return "Money(" + str(self.cents) + ")"

class OnlyRepr:
    def __repr__(self):
        return "<OnlyRepr>"

class Neither:
    pass

m = Money(1250)
print(m)
print(str(m))
print(f"{m} / {m!r} / {m!s}")
print("{} {!r}".format(m, m))
print([m, Money(5)])
print({"k": m})
print(OnlyRepr(), [OnlyRepr()])
print(Neither())
print(m.__str__)
class Sub(Money):
    pass
print(Sub(99))
print(Sub)
