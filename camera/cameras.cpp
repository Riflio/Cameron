#include "cameras.h"
#include <QDateTime>

Cameras::Cameras(QObject *parent) : QObject(parent)
{

}

/**
* @brief Создаём новую камеру
* @param id
* @return
*/
ICamera *Cameras::newCam(int id)
{
  Camera *cam =new Camera(this);
  _cams.insert(id, cam);
  return cam;
}

/**
* @brief Отдаём указанную камеру
* @param id
* @return
*/
ICamera *Cameras::getCam(int id)
{
  return _cams.value(id, nullptr);
}

/**
* @brief Собираем SDP со всех камер
* @details И меняем относительно нашего сервера, что бы запросы шли к нам
* @param trackId - айдишник конкретного трека, или -1 для сбора со всех камер
* @return
*/
ISDP *Cameras::getTotalSDP(int trackId)
{
  TCams::iterator i;
  SDP *sdp =new SDP(this);
  for (i=_cams.begin(); i!=_cams.end(); ++i) {
    Camera *cam =static_cast<Camera*>(i.value());
    if ( trackId>=0 && cam->id()!=trackId ) { continue; }

    //-- Если камера в ошибке, то попробуем сбросить
    if ( cam->status()&Camera::S_ERROR ) { cam->reset(); }

    //-- Если камера ещё не запущена, то придётся ждать коннекта, иначе нам не получить SDP
    while ( !(cam->status()&Camera::S_CONNECTED) && !(cam->status()&Camera::S_ERROR) ) {
      if ( !(cam->status()&Camera::S_STARTED) ) { //-- Если ещё не запустили, запускаем
        if ( !cam->start() ) { break; }
      }
      QCoreApplication::processEvents();
    }

    //-- Если в итоге не удалось подключиться, пропускаем
    if ( !(cam->status()&Camera::S_CONNECTED) ) { continue; }

    SDP::sMedia *media =new SDP::sMedia(*cam->getSDPMedia());
    SDP::sAttribute *control =media->attribytes.value("control");
    if ( control==nullptr ) {
      control =new SDP::sAttribute();
      control->name ="control";
      media->attribytes.insert("control", control);
    }
    control->value =QString("track/%1").arg(cam->id()); //-- Меняем только копию для ответа клиенту
    sdp->medias.append(media);
  }

  //-- Выставим базовые сведения SDP, что бы хоть что-то было
  SDP::sOrigin origin{};
  origin.version =0;
  sdp->origin =origin;

  //-- Сохраняем значения медиаданных для сравнения со следующим описанием
  QList<SDP::sMedia> medias;
  medias.reserve(sdp->medias.size());
  for (const auto media : sdp->medias) { medias.append(*media); }
  auto &description =_sdpVersions[trackId<0 ? -1 : trackId];
  if ( description.sessionId==0 ) {
    _lastSdpSessionId =qMax(_lastSdpSessionId+1, static_cast<long>(QDateTime::currentMSecsSinceEpoch()));
    description.sessionId =_lastSdpSessionId;
  }
  if ( description.version==0 || description.medias!=medias ) {
    ++description.version;
    description.medias =std::move(medias);
  }
  sdp->origin.sessionID =description.sessionId; //-- Не используем от камеры, высчитываем относительно нас т.к. мы по сути прокси и у нас может что-нить поменяться
  sdp->origin.sessionVer =description.version;

  return dynamic_cast<ISDP*>(sdp);
}

TCams Cameras::getCams()
{
  return _cams;
}

Cameras::~Cameras()
{
  qDebug()<<"";
}
