# single inheritance, overriding, super(), method resolution
class Animal:
    sound = "..."
    def __init__(self, name):
        self.name = name
    def speak(self):
        return self.name + " says " + self.sound
    def kind(self):
        return "animal"
    def describe(self):
        return self.name + " is a " + self.kind()

class Dog(Animal):
    sound = "woof"
    def __init__(self, name, tricks=0):
        super().__init__(name)
        self.tricks = tricks
    def kind(self):
        return "dog"
    def speak(self):
        return super().speak() + "!"

class Puppy(Dog):
    def __init__(self, name):
        super().__init__(name, 1)
        self.age = 0
    def kind(self):
        return "puppy (" + super().kind() + ")"

a = Animal("Generic")
d = Dog("Rex", 3)
p = Puppy("Bit")
print(a.speak())
print(d.speak(), d.tricks)
print(p.speak(), p.tricks, p.age)
print(a.describe())
print(d.describe())
print(p.describe())
print(Animal.speak(d))
print(Dog.kind(p))

class Base:
    def __init__(self):
        self.ready = True
class Child(Base):
    pass
print(Child().ready)
class Plain(object):
    def hi(self):
        return "hi"
print(Plain().hi())
class Solo:
    def __init__(self):
        super().__init__()
        self.ok = 1
print(Solo().ok)
