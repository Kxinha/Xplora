#include <QApplication>
#include <QTreeView>
#include <QFileSystemModel>
int main(int c,char**v){QApplication a(c,v);QFileSystemModel m;m.setRootPath("/usr/bin");
QTreeView t;t.setModel(&m);t.setRootIndex(m.index("/usr/bin"));t.resize(900,600);t.show();return a.exec();}
