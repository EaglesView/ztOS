"""What people are asked to say, and what must be heard of it for the command
to be understood: each key is a word or words, with | between ones as good."""

SAY = [
    ("Set an alarm for seven thirty", ["alarm", "seven thirty"]),
    ("Wake me up at six fifteen tomorrow", ["wake me", "six fifteen", "tomorrow"]),
    ("Set a timer for ten minutes", ["timer", "ten minutes"]),
    ("Take me home", ["take me", "home"]),
    ("Search the web for apple pie recipes", ["search", "apple pie"]),
    ("Open the camera", ["open", "camera"]),
    ("Call mom", ["call", "mom|mum"]),
    ("Play some music", ["play", "music"]),
    ("Turn on the flashlight", ["turn on", "flashlight|flash light"]),
    ("Turn off the wi-fi", ["turn off", "wi fi|wifi"]),
    ("Set an alarm for five to nine", ["alarm", "five to nine"]),
    ("Wake me up in twenty minutes", ["wake me", "twenty minutes"]),
    ("Set an alarm for eight every weekday", ["alarm", "eight", "weekday|week day"]),
    ("Cancel my alarm", ["cancel", "alarm"]),
    ("What alarms do I have", ["what", "alarms"]),
    ("Snooze", ["snooze"]),
    ("Set a timer for one hour and a half", ["timer", "hour and a half"]),
    ("Stop the timer", ["stop", "timer"]),
    ("Navigate to the nearest pharmacy", ["navigate", "nearest pharmacy"]),
    ("Directions to the train station", ["directions", "train station"]),
    ("Take me to forty two king street", ["take me", "forty two", "king street"]),
    ("How far is the airport", ["how far", "airport"]),
    ("Find a gas station near me", ["find", "gas station", "near me"]),
    ("Walk to Sherbrooke street", ["walk", "sherbrooke"]),
    ("Search for the weather this weekend", ["search", "weather", "weekend"]),
    ("Look up how tall is mount everest", ["look up", "how tall", "everest"]),
    ("Search the web for used guitars", ["search", "used guitars"]),
    ("Open settings", ["open", "settings"]),
    ("Show me my photos", ["show", "photos"]),
    ("Take a picture", ["take", "picture"]),
    ("Call Alex", ["call", "alex"]),
    ("Send a message to Sarah", ["message", "sarah|sara"]),
    ("Pause the music", ["pause", "music"]),
    ("Next song", ["next", "song"]),
    ("Turn the volume up", ["volume", "up"]),
    ("Set the brightness to fifty percent", ["brightness", "fifty percent"]),
    ("Turn on airplane mode", ["turn on", "airplane"]),
    ("What time is it", ["what", "time"]),
    ("Remind me to buy milk tonight", ["remind me", "milk", "tonight"]),
    ("Cancel the route", ["cancel", "route"]),
]
WHOLE = len(SAY)
# names to call the assistant by: long, with sounds of their own, and known to the model
NAMES = ["Marconi", "Domino", "Juniper", "Calypso", "Magellan", "Maverick"]
SAY += [(f"Hey {n}", [n.lower()]) for n in NAMES]
SAY += [(f"{n}, set a timer for ten minutes", [n.lower(), "timer", "ten minutes"]) for n in NAMES]
SHORT = [0, 1, 3, 4, 6, 8, 11, 18, 20, 32, 34, 39]     # for far away, and over music
FIRST = [0, 3, 4, 7, 8]                               # for someone new

SETS = {
    "first": ("a first try", "five things to say, about a minute", FIRST),
    "near": ("close by", "in a quiet room, the phone in your hand", list(range(WHOLE))),
    "far": ("across the room", "in a quiet room, the phone 2 metres away", SHORT),
    "music": ("over music", "in your hand, with music playing in the room", SHORT),
    "names": ("a name for it", "six names, said twice, to see which is heard best", list(range(WHOLE, len(SAY)))),
}

# words a command may hold besides those above, for listening to our words only
MORE = """zero one two three four five six seven eight nine ten eleven twelve thirteen fourteen fifteen
sixteen seventeen eighteen nineteen twenty thirty forty fifty sixty hundred half quarter past o'clock
second seconds minute hours morning afternoon evening noon midnight today monday tuesday wednesday
thursday friday saturday sunday please hey start resume skip previous louder quieter down close
bluetooth map maps browser gallery messages phone drive route way go get show timers avenue road work
google internet dad""".split()


def plain(text: str) -> str:
    return " ".join("".join(c if c.isalnum() or c == "'" else " " for c in text.lower()).split())


def words() -> list:
    found = dict.fromkeys(MORE)
    for text, _ in SAY:
        found.update(dict.fromkeys(plain(text).split()))
    return list(found)


def understood(heard: str, keys: list) -> bool:
    text = f" {plain(heard)} "
    return all(any(f" {way} " in text for way in key.split("|")) for key in keys)


def errors(said: str, heard: str) -> int:
    """Words wrong, missing or too many."""
    a, b = plain(said).split(), plain(heard).split()
    row = list(range(len(b) + 1))
    for i, x in enumerate(a, 1):
        last, row = row, [i]
        for j, y in enumerate(b, 1):
            row.append(min(last[j] + 1, row[-1] + 1, last[j - 1] + (x != y)))
    return row[-1]
