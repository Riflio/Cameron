#ifndef ISDP_H
#define ISDP_H

#include <QByteArray>
#include <QMap>
#include <QHostAddress>
#include <utility>

class ISDP
{
public:
  virtual ~ISDP() {}

  virtual bool parse(QByteArray data)=0;
  virtual bool make(QByteArray &data)=0;

  /// @brief Время начала и ожидания сессии
  struct sTiming {
    int start =0;
    int stop =0;
  };

  /// @brief Атрибуты базовой инфы/медиа
  class sAttribute {
  public:
    QString name; ///< Название
    QString value; ///< Значение
    QMap<QString, QString> parameters; //-- Параметры атрибута
  };

  /// @brief Базовая инфа
  class sOrigin {
  public:
    int version; //-- Версия протокола
    QString sessionUser; //-- Юзер сессии
    long int sessionID; //-- Идентификатор сессии
    long int sessionVer; //-- Версия сессии
    QString creatorName; //-- Идентификатор владельца
    QString netType; //-- Сетевой протокол
    QHostAddress host; //-- Адрес хоста
    sTiming timing; //-- Начало и завершение трансляции
    QMap<QString, sAttribute*> attribytes; //-- Аттрибуты. Ключ - название атрибута
  };

  /// @brief Возможные типы медиа
  enum mediaTypes {
    MT_VIDEO,
    MT_AUDIO
  };

  class sMedia {
  public:
    sMedia() =default;
    sMedia(const sMedia &other): type(other.type), port(other.port), profile(other.profile), codecs(other.codecs)
    {
      for (auto i=other.attribytes.cbegin(); i!=other.attribytes.cend(); ++i) {
        attribytes.insert(i.key(), i.value()? new sAttribute(*i.value()) : nullptr);
      }
    }

    sMedia &operator=(const sMedia &other)
    {
      if ( this==&other ) { return *this; }
      sMedia copy(other);
      std::swap(type, copy.type);
      std::swap(port, copy.port);
      profile.swap(copy.profile);
      codecs.swap(copy.codecs);
      attribytes.swap(copy.attribytes);
      return *this;
    }

    ~sMedia() { qDeleteAll(attribytes); }
    mediaTypes type =MT_VIDEO; //-- Тип
    int port =0; //-- Порт
    QString profile; //-- Профиль
    QList<QString> codecs; //-- Поддерживаемые кодеки
    QMap<QString, sAttribute*> attribytes; //-- Аттрибуты. Ключ - название атрибута
  };

};

#endif // ISDP_H
