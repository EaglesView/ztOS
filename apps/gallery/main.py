"""The photos on the phone."""

import os
import sys

import ztos
from PySide6.QtCore import QTimer
from PySide6.QtWidgets import QWidget

from common import Gallery, count_of, counted, tr
from grid import Cover, Grid, Pair
import library
from library import Photo
from viewer import Bar, Viewer


class Actions:
    """What can be done to photos, from wherever they are shown."""

    def __init__(self, app, g):
        self.app, self.g = app, g

    def open(self, photos, photo):
        self.app.push(Viewer(self.app, self.g, photos, photo, self))

    def delete(self, paths, then=lambda: None):
        n = len(paths)

        def answered(i):
            if i != 0:
                return
            failed = self.g.lib.delete(paths)
            ztos.haptic("click")
            self.g.changed.emit()
            then()
            if failed:
                ztos.message(tr("Not deleted", "Non supprimé"), "\n".join(map(os.path.basename, failed[:5])))
        film = n == 1 and library.is_film(paths[0])
        what = (tr("Delete this video?", "Supprimer cette vidéo ?") if film else tr("Delete this photo?", "Supprimer cette photo ?") if n == 1
                else tr(f"Delete {counted(paths)}?", f"Supprimer {counted(paths)} ?"))
        ztos.message(what,
                     tr("You can bring it back from “recently deleted”." if n == 1 else "You can bring them back from “recently deleted”.",
                        "Vous pourrez la reprendre dans « supprimées »." if n == 1 else "Vous pourrez les reprendre dans « supprimées »."),
                     (tr("delete", "supprimer"), tr("cancel", "annuler")), answered)

    def ask_name(self, title, done, text=""):
        """`done(name)` returns what is wrong with it, or nothing."""
        box = ztos.TextBox("", text, placeholder=tr("name", "nom"))

        def answered(i):
            ztos.osk(False)
            if i == 0:
                wrong = done(box.text())
                if wrong == "taken":
                    ztos.message(tr("There is already an album of that name", "Un album porte déjà ce nom"))
        d = ztos.Dialog(title, "", (tr("save", "enregistrer"), tr("cancel", "annuler")), answered, content=box)
        box.submitted.connect(lambda _: d.close_with(0))
        QTimer.singleShot(420, box.field.setFocus)

    def add_to_album(self, paths, then=lambda: None):
        self.app.push(Choose(self, paths, then))


class Choose(ztos.Page):
    def __init__(self, actions, paths, then):
        super().__init__(tr("add to", "ajouter à"))
        self.a, self.paths, self.then = actions, paths, then
        self.entry(tr("new album", "nouvel album"), "", self.new)
        for name, photos in actions.g.lib.albums().items():
            self.entry(name, counted(photos), lambda n=name: self.put(n))

    def new(self):
        def made(name):
            wrong = self.a.g.lib.new_album(name)
            if not wrong:
                self.put(" ".join(name.split()))
            return wrong
        self.a.ask_name(tr("New album", "Nouvel album"), made)

    def put(self, name):
        self.a.g.lib.put(name, self.paths)
        ztos.haptic("click")
        self.a.g.changed.emit()
        self.then()
        self.a.app.pop()


class Shelf(ztos.Page):
    """A page of photos."""

    def __init__(self, actions, title, photos, empty="", dated=True):
        super().__init__(title)
        self.a, self.g, self.photos, self.empty = actions, actions.g, photos, empty
        self.list.setContentsMargins(0, 0, 0, 24)
        self.grid = Grid(self.g, dated)
        self.grid.opened.connect(lambda p: self.a.open(self.grid.photos, p))
        self.words = ztos._label("", ztos.FONT_REGULAR, 16, ztos.GREY)
        self.words.setContentsMargins(ztos.MARGIN, 12, ztos.MARGIN, 0)
        self.add(self.words)
        self.add(self.grid)
        self.g.changed.connect(self.fill)
        self.fill()

    def fill(self):
        photos = self.photos()
        self.words.setText("" if photos else self.empty if self.g.loaded else "")
        self.words.setVisible(not photos and self.g.loaded)
        self.grid.show_photos(photos)

    def back(self) -> bool:
        if self.grid.choosing:
            self.grid.stop_choosing()
            return True
        return False


class Chooser:
    """The buttons under a page of photos, while photos are being chosen."""

    def __init__(self, actions, bar: Bar, grid, usual, album=lambda: ""):
        self.a, self.bar, self.grid, self.usual, self.album = actions, bar, grid, usual, album
        if "add" not in bar.buttons:
            bar.button("add", "album", tr("add to", "ajouter"), lambda: self.bar.now.add())
            bar.button("like", "heart", tr("favourite", "favori"), lambda: self.bar.now.like())
            bar.button("remove", "delete", tr("delete", "supprimer"), lambda: self.bar.now.delete())
            bar.button("done", "cancel", tr("cancel", "annuler"), lambda: self.bar.now.grid.stop_choosing())
        grid.chosen.connect(self.show)

    def show(self):
        self.bar.now = self
        self.bar.only(*(("add", "like", "remove", "done") if self.grid.choosing else self.usual()))

    def picks(self):
        return [p.path for p in self.grid.photos if p.path in self.grid.picks]

    def add(self):
        if self.picks():
            self.a.add_to_album(self.picks(), self.grid.stop_choosing)

    def like(self):
        paths = self.picks()
        if paths:
            self.a.g.lib.favour(paths, not all(map(self.a.g.lib.is_favourite, paths)))
            self.grid.stop_choosing()
            self.a.g.changed.emit()

    def delete(self):
        paths = self.picks()
        if not paths:
            return
        name = self.album()
        if not name:
            self.a.delete(paths, self.grid.stop_choosing)
            return

        def out():
            self.a.g.lib.take_out(name, paths)
            self.grid.stop_choosing()
            self.a.g.changed.emit()
        ztos.menu(self.bar.buttons["remove"], [
            (tr("take out of the album", "retirer de l'album"), out),
            (tr("delete from the phone", "supprimer du téléphone"), lambda: self.a.delete(paths, self.grid.stop_choosing))])


class AlbumPage(Shelf):
    def __init__(self, actions, title, photos, empty="", album=""):
        super().__init__(actions, title, photos, empty)
        self.album = album
        self.bar_ = Bar()
        self.layout().addWidget(self.bar_)
        self.bar_.button("select", "select", tr("select", "choisir"), self.grid.start_choosing)
        self.bar_.button("more", "more", tr("more", "plus"), self.more)
        self.chooser = Chooser(actions, self.bar_, self.grid, lambda: ("select", "more") if self.album else ("select",), lambda: self.album)
        self.chooser.show()

    def more(self):
        ztos.menu(self.bar_.buttons["more"], [(tr("rename", "renommer"), self.rename), (tr("delete the album", "supprimer l'album"), self.drop)])

    def rename(self):
        def done(name):
            wrong = self.g.lib.rename_album(self.album, name)
            if not wrong:
                self.album = self.title = " ".join(name.split())
                self.g.changed.emit()
            return wrong
        self.a.ask_name(tr("Rename the album", "Renommer l'album"), done, self.album)

    def drop(self):
        def answered(i):
            if i == 0:
                self.g.lib.drop_album(self.album)
                self.a.app.pop()
                self.g.changed.emit()
        ztos.message(tr("Delete this album?", "Supprimer cet album ?"), tr("Its photos stay on the phone.", "Ses photos restent sur le téléphone."),
                     (tr("delete", "supprimer"), tr("cancel", "annuler")), answered)


class Deleted(ztos.Page):
    def __init__(self, actions):
        super().__init__(tr("recently deleted", "supprimées"))
        self.a, self.g, self.was = actions, actions.g, {}
        self.list.setContentsMargins(0, 0, 0, 24)
        self.words = ztos._label("", ztos.FONT_REGULAR, 16, ztos.GREY)
        self.words.setContentsMargins(ztos.MARGIN, 4, ztos.MARGIN, 12)
        self.add(self.words)
        self.grid = Grid(self.g, dated=False)
        self.grid.opened.connect(lambda p: (self.grid.start_choosing(), self.grid.toggle(p, True)))
        self.add(self.grid)
        self.bar_ = Bar()
        self.layout().addWidget(self.bar_)
        self.bar_.button("select", "select", tr("select", "choisir"), self.grid.start_choosing)
        self.bar_.button("restore", "restore", tr("bring back", "reprendre"), self.restore)
        self.bar_.button("destroy", "delete", tr("for good", "pour de bon"), self.destroy_)
        self.bar_.button("done", "cancel", tr("cancel", "annuler"), self.grid.stop_choosing)
        self.grid.chosen.connect(self.buttons)
        self.fill()

    def buttons(self):
        self.bar_.only(*(("restore", "destroy", "done") if self.grid.choosing else ("select",) if self.was else ()))

    def fill(self):
        gone = self.g.lib.deleted()
        self.was = {p.path: was for p, was in gone}
        self.words.setText(tr("Tap one to bring it back.", "Touchez une photo pour la reprendre.") if gone else tr("Nothing here.", "Rien ici."))
        self.grid.show_photos([p for p, _ in gone])
        self.buttons()

    def restore(self):
        picks = list(self.grid.picks)
        failed = [p for p in picks if not self.g.lib.restore(p, self.was[p])]
        self.grid.stop_choosing()
        self.fill()
        self.g.scan()
        if failed:
            ztos.message(tr("Not brought back", "Non reprises"), tr("There is a picture of the same name where they were.", "Une image du même nom a pris leur place."))

    def destroy_(self):
        picks = list(self.grid.picks)
        if not picks:
            return

        def answered(i):
            if i == 0:
                for p in picks:
                    self.g.lib.destroy(p)
                self.grid.stop_choosing()
                self.fill()
                self.g.changed.emit()
        ztos.message(tr("Delete for good?", "Supprimer pour de bon ?"), tr(f"{counted(picks)}. This cannot be undone.", f"{counted(picks)}. C'est définitif."),
                     (tr("delete", "supprimer"), tr("cancel", "annuler")), answered)

    def back(self):
        if self.grid.choosing:
            self.grid.stop_choosing()
            return True
        return False


class Albums(ztos.Page):
    def __init__(self, actions):
        super().__init__(tr("albums", "albums"))
        self.a, self.g = actions, actions.g
        self.g.changed.connect(self.fill)
        self.now = None

    def _open(self, title, photos, empty="", album=""):
        self.a.app.push(AlbumPage(self.a, title, photos, empty, album))

    def fill(self):
        lib = self.g.lib
        roll, liked, stickers, albums, folders = lib.roll(), lib.favourites(), lib.sticker_photos(), lib.albums(), lib.folders()
        gone = lib.deleted()
        cover = lambda name, ps: (name, len(ps), ps[0].key if ps else "")
        now = [cover("", roll), cover("", liked), cover("", stickers), [cover(n, p) for n, p in albums.items()],
               [cover(n, p) for n, p in folders.items()], len(gone)]
        if now == self.now:
            return
        self.now = now
        at = self._scroll
        self.clear()
        t_roll, t_like, t_stick = tr("camera roll", "pellicule"), tr("favourites", "favoris"), tr("stickers", "autocollants")
        self._pairs([
            Cover(self.g, t_roll, roll, lambda: self._open(t_roll, lib.roll, NO_ROLL)),
            Cover(self.g, t_like, liked, lambda: self._open(t_like, lib.favourites, NO_LIKED), glyph="glyphs/heart.svg"),
            Cover(self.g, t_stick, stickers, lambda: self._open(t_stick, lib.sticker_photos, NO_STICKERS), glyph="glyphs/sticker.svg")])
        self.section(tr("my albums", "mes albums"))
        if albums:
            self._pairs([Cover(self.g, n, p, lambda n=n: self._open(n, lambda: lib.album(self.a.app.page.album if isinstance(self.a.app.page, AlbumPage) and self.a.app.page.album else n), NO_ALBUM, n), glyph="glyphs/album.svg") for n, p in albums.items()])
        else:
            self.text(tr("Make one with “new”, below.", "Créez-en un avec « nouveau », ci-dessous."), 15, ztos.GREY)
        if folders:
            self.section(tr("other folders", "autres dossiers"))
            self._pairs([Cover(self.g, n, p, lambda n=n: self._open(n, lambda: lib.folders().get(n, []))) for n, p in folders.items()])
        if gone:
            self.entry(tr("recently deleted", "supprimées récemment"), counted([p for p, _ in gone]), lambda: self.a.app.push(Deleted(self.a)))
        self._fit()
        self.scroll_to(at)

    def _pairs(self, covers):
        for i in range(0, len(covers), 2):
            self.add(Pair(covers[i:i + 2]))
            self.space(10)


class Search(ztos.Page):
    def __init__(self, actions):
        super().__init__(tr("search", "rechercher"))
        self.a, self.g = actions, actions.g
        self.list.setContentsMargins(0, 0, 0, 24)
        holder = QWidget()
        from PySide6.QtWidgets import QVBoxLayout
        box = QVBoxLayout(holder)
        box.setContentsMargins(ztos.MARGIN, 4, ztos.MARGIN, 8)
        self.box = ztos.TextBox("", placeholder=tr("dog, red car, december…", "chien, voiture rouge, décembre…"), on_submit=lambda _: (ztos.osk(False), self.ask()))
        box.addWidget(self.box)
        self.words = ztos._label("", ztos.FONT_REGULAR, 15, ztos.GREY)
        self.words.setWordWrap(True)
        box.addWidget(self.words)
        self.add(holder)
        self.grid = Grid(self.g, dated=False, choose=False)
        self.grid.opened.connect(lambda p: self.a.open(self.grid.photos, p))
        self.add(self.grid)
        self.turn = 0
        self._soon = QTimer(self, singleShot=True, interval=350)
        self._soon.timeout.connect(self.ask)
        self.box.changed.connect(lambda _: self._soon.start())
        self._again = QTimer(self, singleShot=True, interval=1500)
        self._again.timeout.connect(self.ask)
        self.g.looked.connect(lambda: self._again.isActive() or self._again.start())
        self.g.changed.connect(self.ask)
        self.say()

    def shown(self):
        if not self.box.text():
            self.box.field.setFocus()

    def say(self, found=None, sure=True):
        known, all_ = self.g.progress()
        if found == 0:
            text = tr("Nothing found.", "Rien trouvé.")
        elif found and not sure:
            text = tr("Nothing certain. The closest:", "Rien de sûr. Les plus proches :")
        elif found:
            text = counted(self.grid.photos)
        else:
            text = tr("Type what is in the photo, or when it was taken. The photos never leave the phone.",
                      "Écrivez ce qu'on voit sur la photo, ou sa date. Les photos ne quittent jamais le téléphone.")
        if not self.g.can_search:
            text += "\n" + tr("Finding by what is in them is not installed.", "La recherche par contenu n'est pas installée.")
        elif known < all_:
            text += "\n" + tr(f"Still looking through them: {known} of {all_}.", f"Examen en cours : {known} sur {all_}.")
        self.words.setText(text)

    def ask(self):
        text = self.box.text().strip()
        self.turn += 1
        turn = self.turn
        if not text:
            self.grid.show_photos([])
            self.say()
            return

        def found(photos, sure):
            if turn == self.turn:
                if [p.key for p in photos] != [p.key for p in self.grid.photos]:
                    self.grid.show_photos(photos)
                self.say(len(photos), sure)
        self.g.search(text, found)


NO_ROLL = tr("The photos and videos you take appear here.", "Les photos et vidéos que vous prenez apparaissent ici.")
NO_LIKED = tr("Photos you give a heart are kept here.", "Les photos que vous aimez sont gardées ici.")
NO_STICKERS = tr("Hold what stands out in a photo to lift it out, and save it here.", "Maintenez le sujet d'une photo pour le détacher et le garder ici.")
NO_ALBUM = tr("Nothing in it yet: hold a photo anywhere, then “add to”.", "Encore vide : maintenez une photo, puis « ajouter ».")


class Home(ztos.Pivot):
    def __init__(self, app, g):
        self.a = Actions(app, g)
        self.roll = Shelf(self.a, tr("camera roll", "pellicule"), g.lib.roll, NO_ROLL)
        self.albums = Albums(self.a)
        self.liked = Shelf(self.a, tr("favourites", "favoris"), g.lib.favourites, NO_LIKED)
        super().__init__([self.roll, self.albums, self.liked])
        self.bar_ = Bar()
        self.layout().addWidget(self.bar_)
        self.bar_.button("search", "search", tr("search", "chercher"), lambda: app.push(Search(self.a)))
        self.bar_.button("select", "select", tr("select", "choisir"), lambda: self.current().grid.start_choosing())
        self.bar_.button("new", "add", tr("new", "nouveau"), self.new)
        self.choosers = {0: Chooser(self.a, self.bar_, self.roll.grid, self.usual), 2: Chooser(self.a, self.bar_, self.liked.grid, self.usual)}
        self.turned.connect(self.buttons)
        self.buttons()

    def usual(self):
        return ("search", "new") if self.index == 1 else ("search", "select")

    def buttons(self, *_):
        for i, c in self.choosers.items():
            if i != self.index and c.grid.choosing:
                c.grid.stop_choosing()
        c = self.choosers.get(self.index)
        c.show() if c else self.bar_.only(*self.usual())

    def new(self):
        def made(name):
            wrong = self.a.g.lib.new_album(name)
            if not wrong:
                self.a.g.changed.emit()
            return wrong
        self.a.ask_name(tr("New album", "Nouvel album"), made)


def main():
    app = ztos.App()
    g = Gallery()
    app.qt.aboutToQuit.connect(g.close)
    home = Home(app, g)
    asked = [a for a in sys.argv[1:] if not a.startswith("-")]
    g.scan()
    if asked and os.path.isfile(asked[0]):
        path = os.path.abspath(asked[0])

        def first():
            """Opened on a photo, from a file or another app."""
            g.changed.disconnect(first)
            photo = g.lib.by_path.get(path)
            photos = next((ps for ps in (g.lib.roll(), *g.lib.folders().values(), g.lib.sticker_photos()) if photo in ps), None)
            if photo is None:
                photo = Photo(path, os.stat(path))
                g.lib.guests[path] = g.lib.by_path[path] = photo
            home.a.open(photos or [photo], photo)
        g.changed.connect(first)
    return app.run(home)


if __name__ == "__main__":
    sys.exit(main())
