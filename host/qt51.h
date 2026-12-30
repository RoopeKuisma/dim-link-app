/* SPDX-License-Identifier: MIT
 * Qt 5.1.0 + IVIExtension.dll ABI declarations for Volvo SPA IHU 3.2 (MSVC 2008 ARM). */
#pragma once
#include <ihu/ihu.h>
typedef unsigned short ushort_t;
class QEvent { public: enum Type { KeyPress = 6, KeyRelease = 7 }; Type type() const; };
class QKeyEvent { public: int key() const; bool isAutoRepeat() const; };
class QChildEvent; class QMetaMethod; class QObject; class QMessageLogContext;
namespace Qt {
enum ConnectionType { AutoConnection, DirectConnection };
enum TimerType { PreciseTimer, CoarseTimer };
enum GlobalColor { transparent = 19 };
}
class QTimerEvent { public: int timerId() const; };
class QString {
public:
  ~QString();
  static QString fromWCharArray(const ushort_t *s, int n);
  const ushort_t *utf16() const;
  void *d;
};
class QUrl { public: ~QUrl(); static QUrl fromLocalFile(const QString &path); void *d; };
class QVariant { public: QVariant(int v); ~QVariant(); alignas(8) char d[16]; };
class QColor { public: QColor(Qt::GlobalColor c); char d[16]; };
struct QByteArrayData { int ref, size; unsigned alloc; int offset; };

struct QMetaObject {
  enum Call { InvokeMetaMethod };
  class Connection { public: ~Connection(); void *d; };
  const QMetaObject *superdata;
  const void *stringdata;
  const unsigned *data;
  void (*metacall)(QObject *, Call, int, void **);
  const QMetaObject **related;
  void *extra;
};

class QObject {
public:
  virtual const QMetaObject *metaObject() const;
  virtual void *qt_metacast(const char *name);
  virtual int qt_metacall(QMetaObject::Call c, int id, void **a);
  explicit QObject(QObject *parent);
  virtual ~QObject();
  virtual bool event(QEvent *e);
  virtual bool eventFilter(QObject *o, QEvent *e);
  static QMetaObject::Connection connect(const QObject *from, const char *signal, const QObject *to, const char *slot, Qt::ConnectionType type);
  void installEventFilter(QObject *o);
  int startTimer(int ms, Qt::TimerType type);
  bool setProperty(const char *name, const QVariant &v);
protected:
  virtual void timerEvent(QTimerEvent *e);
  virtual void childEvent(QChildEvent *e);
  virtual void customEvent(QEvent *e);
  virtual void connectNotify(const QMetaMethod &m);
  virtual void disconnectNotify(const QMetaMethod &m);
  void *d_ptr;
};

class QWindow { public: void show(); void hide(); void requestActivate(); void resize(int w, int h); };
class QQuickItem;
class QQuickWindow { public: void setColor(const QColor &c); void update(); };
class QQuickView {
public:
  enum ResizeMode { SizeViewToRootObject, SizeRootObjectToView };
  explicit QQuickView(QWindow *parent);
  void setSource(const QUrl &url);
  void setResizeMode(ResizeMode mode);
  QQuickItem *rootObject() const;
  template <class T> T *as() { return reinterpret_cast<T *>(this); }
};
class QGuiApplication { public: QGuiApplication(int &argc, char **argv, int flags); static int exec(); };
enum QtMsgType { QtDebugMsg };
typedef void (*QtMessageHandler)(QtMsgType, const QMessageLogContext &, const QString &);
QtMessageHandler qInstallMessageHandler(QtMessageHandler h);

/* LayoutInfo from QIVIBuiltInSystemUI::getWidgetAttribute */
struct Layout { int x, y, w, h, free_x, free_y; unsigned state; };

/* Verified 8-byte item struct for QIVIBuiltInDIM::requestSetAppItemInfo (IVIExtension.dll 0x1003777c) */
struct QIVIBuiltInDIM_AppItemInfo {
  unsigned int id;
  QString      text;
};

inline void *operator new(unsigned int, void *p) { return p; }
