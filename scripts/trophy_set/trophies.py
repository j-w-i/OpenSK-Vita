"""The 76 trophies in the order of the PlayStation list. The place is the number the game's scripts give to
Game.AddAchievement, so nothing may move. Each row: grade, picture, English name and text.

The other languages are in texts/, a file for each the Vita can be set to: what the set is, the sentence for a finished
quest ({} is the trophy's name), then a line for each trophy: number, name | text. No text: that sentence. The names are those
of the game's own translation. Where there is none, the game is played in English, so its names stay English."""
import os

BASE = 51  # the platinum (0) and the 50 it asks for; what follows comes with the three add-ons and does not count for it

TROPHIES = [
    ('P', 'laurels-trophy', 'Platinum', 'Earn the other 50 trophies of the main game'),
    ('B', 'breaking-chain', 'Unbound', 'Complete "Unbound"'),
    ('B', 'bird-claw', 'Bleak Falls Barrow', 'Complete "Bleak Falls Barrow"'),
    ('B', 'shouting', 'The Way of the Voice', 'Complete "The Way of the Voice"'),
    ('B', 'domino-mask', 'Diplomatic Immunity', 'Complete "Diplomatic Immunity"'),
    ('B', 'stone-tablet', "Alduin's Wall", 'Complete "Alduin\'s Wall"'),
    ('B', 'scroll-unfurled', 'Elder Knowledge', 'Complete "Elder Knowledge"'),
    ('B', 'dragon-head', 'The Fallen', 'Complete "The Fallen"'),
    ('G', 'spiked-dragon-head', 'Dragonslayer', 'Complete "Dragonslayer"'),
    ('B', 'crossed-swords', 'Take Up Arms', 'Join the Companions'),
    ('B', 'pouring-chalice', 'Blood Oath', 'Become a member of the Circle'),
    ('S', 'battle-axe', 'Glory of the Dead', 'Complete "Glory of the Dead"'),
    ('B', 'magic-gate', 'Gatekeeper', 'Join the College of Winterhold'),
    ('B', 'crystal-ball', 'Revealing the Unseen', 'Complete "Revealing the Unseen"'),
    ('S', 'warlock-eye', 'The Eye of Magnus', 'Complete "The Eye of Magnus"'),
    ('B', 'lockpicks', 'Taking Care of Business', 'Join the Thieves Guild'),
    ('B', 'skeleton-key', 'Darkness Returns', 'Complete "Darkness Returns"'),
    ('S', 'cloak-dagger', 'One with the Shadows', 'Return the Thieves Guild to its former glory'),
    ('B', 'black-hand-shield', 'With Friends Like These...', 'Join the Dark Brotherhood'),
    ('B', 'dagger-rose', 'Bound Until Death', 'Complete "Bound Until Death"'),
    ('S', 'skeletal-hand', 'Hail Sithis!', 'Complete "Hail Sithis!"'),
    ('B', 'knight-banner', 'Taking Sides', 'Join the Stormcloaks or the Imperial Legion'),
    ('B', 'tower-flag', 'War Hero', 'Capture Fort Sungard or Fort Greenwall'),
    ('S', 'castle', 'Hero of Skyrim', 'Capture Solitude or Windhelm'),
    ('B', 'stone-path', 'Sideways', 'Complete 10 side quests'),
    ('B', 'shaking-hands', 'Hero of the People', 'Complete 50 miscellaneous objectives'),
    ('B', 'axe-in-log', 'Hard Worker', 'Chop wood, mine ore and cook food'),
    ('S', 'robber-hand', 'Thief', 'Pick 50 locks and 50 pockets'),
    ('B', 'snake-tongue', 'Snake Tongue', 'Persuade, bribe and intimidate someone'),
    ('B', 'star-altar', 'Blessed', 'Choose the blessing of a Standing Stone'),
    ('S', 'menhir', 'Standing Stones', 'Find 13 Standing Stones'),
    ('B', 'house-keys', 'Citizen', 'Buy a house'),
    ('B', 'imprisoned', 'Wanted', 'Escape from jail'),
    ('B', 'linked-rings', 'Married', 'Get married'),
    ('B', 'anvil-impact', 'Artificer', 'Make a smithed item, an enchanted item and a potion'),
    ('B', 'robber-mask', 'Master Criminal', 'Have a bounty of 1,000 gold in all nine holds'),
    ('S', 'coins-pile', 'Golden Touch', 'Have 100,000 gold'),
    ('S', 'cave-entrance', 'Delver', 'Clear 50 dungeons'),
    ('S', 'star-swirl', 'Skill Master', 'Raise a skill to 100'),
    ('S', 'treasure-map', 'Explorer', 'Discover 100 locations'),
    ('B', 'open-book', 'Reader', 'Read 50 skill books'),
    ('B', 'devil-mask', 'Daedric Influence', 'Acquire a Daedric artifact'),
    ('S', 'magic-portal', 'Oblivion Walker', 'Collect 15 Daedric artifacts'),
    ('B', 'dragon-spiral', 'Dragon Soul', 'Absorb a dragon soul'),
    ('B', 'double-dragon', 'Dragon Hunter', 'Absorb 20 dragon souls'),
    ('B', 'sonic-shout', 'Words of Power', 'Learn all three words of a shout'),
    ('S', 'lightning-shout', "Thu'um Master", 'Learn 20 shouts'),
    ('B', 'light-helm', 'Apprentice', 'Reach level 5'),
    ('B', 'viking-helmet', 'Adept', 'Reach level 10'),
    ('B', 'horned-helm', 'Expert', 'Reach level 25'),
    ('S', 'overlord-helm', 'Master', 'Reach level 50'),
    # Dawnguard
    ('B', 'resting-vampire', 'Awakening', 'Complete "Awakening"'),
    ('B', 'ghost', 'Beyond Death', 'Complete "Beyond Death"'),
    ('S', 'stake-hammer', 'Kindred Judgment', 'Complete "Kindred Judgment"'),
    ('S', 'gears', 'Lost to the Ages', 'Complete "Lost to the Ages"'),
    ('B', 'soul', 'Soul Tear', 'Learn all three words of Soul Tear'),
    ('B', 'lightning-bow', "Auriel's Bow", "Use the special power of Auriel's Bow"),
    ('B', 'werewolf', 'Werewolf Mastered', 'Gain 11 werewolf perks'),
    ('B', 'vampire-dracula', 'Vampire Mastered', 'Gain 11 vampire perks'),
    ('B', 'duality-mask', 'A New You', 'Have your face changed'),
    ('S', 'fire-breath', 'Legend', 'Defeat a Legendary Dragon'),
    # Hearthfire
    ('B', 'ages', 'Proud Parent', 'Adopt a child'),
    ('B', 'wooden-sign', 'Landowner', 'Buy a plot of land'),
    ('B', 'family-house', 'Architect', 'Build three wings on a house'),
    ('B', 'field', 'Land Baron', 'Buy three plots of land'),
    ('B', 'viking-longhouse', 'Master Architect', 'Build three houses'),
    # Dragonborn
    ('B', 'drakkar', 'Outlander', 'Arrive on Solstheim'),
    ('B', 'temple-gate', 'The Temple of Miraak', 'Complete "The Temple of Miraak"'),
    ('B', 'secret-book', 'The Path of Knowledge', 'Complete "The Path of Knowledge"'),
    ('S', 'tentacle-strike', 'At the Summit of Apocrypha', 'Complete "At the Summit of Apocrypha"'),
    ('B', 'dragon-orb', 'Dragon Aspect', 'Learn all three words of Dragon Aspect'),
    ('S', 'black-book', 'Hidden Knowledge', 'Learn the secrets of five Black Books'),
    ('B', 'crystal-cluster', 'Stalhrim Crafter', 'Craft an item out of Stalhrim'),
    ('B', 'wyvern', 'Dragonrider', 'Tame and ride five dragons'),
    ('B', 'raven', 'Raven Rock Owner', 'Own a house in Raven Rock'),
    ('S', 'icebergs', 'Solstheim Explorer', 'Discover 30 locations on Solstheim'),
]


def texts(lang):
    """(what the set is, [(name, text)]) of texts/<lang>.txt"""
    with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'texts', lang + '.txt'), encoding='utf-8') as f:
        lines = [l.rstrip('\n') for l in f if not l.startswith('#')]
    about, quest = (lines[i].split(None, 1)[1] for i in (0, 1))
    rows = []
    for i, line in enumerate(lines[2:]):
        number, row = line.split(' ', 1)
        name, _, text = row.partition(' | ')
        assert int(number) == i and name and len(name.encode()) < 128, (lang, line)
        rows.append((name, text or quest.format(name)))
    assert len(rows) == len(TROPHIES), lang
    return about, rows
