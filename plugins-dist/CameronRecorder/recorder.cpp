#include "recorder.h"
#include <QXmlStreamReader>
#include <QXmlStreamWriter>
#include <QDebug>
#include <QStringList>

/**
* @brief Извлекаем параметры кодека из SDP камеры
* @param media
* @return
*/
static QList<QByteArray> sdpCodecParameterSets(const ISDP::sMedia *media)
{
  QList<QByteArray> parameterSets;
  const auto appendBase64ParameterSet =[&parameterSets](const QString &rawParameterSet){
    const QByteArray parameterSet =QByteArray::fromBase64(rawParameterSet.toUtf8());
    if ( !parameterSet.isEmpty() ) { parameterSets.append(parameterSet); }
  };
  if ( media==nullptr ) { return parameterSets; }
  const ISDP::sAttribute *fmtp =media->attribytes.value("fmtp", nullptr);
  if ( fmtp==nullptr ) { return parameterSets; }

  const QString rawH264ParameterSets =fmtp->parameters.value("sprop-parameter-sets");
  if ( !rawH264ParameterSets.isEmpty() ) {
    const QStringList rawSPSPPS =rawH264ParameterSets.split(',');
    if ( rawSPSPPS.count()==2 ) {
      appendBase64ParameterSet(rawSPSPPS[0]);
      appendBase64ParameterSet(rawSPSPPS[1]);
    }
  }

  const QStringList h265ParameterNames ={
    "sprop-vps",
    "sprop-sps",
    "sprop-pps"
  };
  for (const QString &parameterName : h265ParameterNames) {
    appendBase64ParameterSet(fmtp->parameters.value(parameterName));
  }

  return parameterSets;
}

Recorder::Recorder(QObject *parent, ICamera *camera, const TRecorderSettings &settings): QObject(parent), _camera(camera),_settings(settings)
{
  //-- Создаём сам поток записи
  _thread =new QThread(this);
  _recorderThread =new RecorderThread();
  _recorderThread->moveToThread(_thread);
  connect(_thread, &QThread::finished, _recorderThread, &QObject::deleteLater);
  connect(_recorderThread, &RecorderThread::errored, this, &Recorder::onRecorderThreadError);
  _thread->start();

  //-- Будем проверять по таймеру пора ли новый файл записи (по ограничениям из настроек). Здесь, что бы не нагружать проверками сам поток записи.
  _makeNewRecFileIfNeedTimer =new QTimer(this);
  _makeNewRecFileIfNeedTimer->setInterval(1000); //TODO: В настройки время проверки
  connect(_makeNewRecFileIfNeedTimer, &QTimer::timeout, this, &Recorder::makeNewRecFileIfNeed);
  _retryTimer =new QTimer(this);
  _retryTimer->setInterval(1000);
  _retryTimer->setSingleShot(true);
  connect(_retryTimer, &QTimer::timeout, this, &Recorder::startRec);
  //-- Обрабатываем ошибки камеры
  connect(dynamic_cast<QObject*>(_camera), SIGNAL(errored()), this, SLOT(onCameraError()));
  connect(dynamic_cast<QObject*>(_camera), SIGNAL(disconnected()), this, SLOT(onCameraError()));
}

Recorder::~Recorder()
{    
  qDebug()<<"";
  Recorder::stopRec();
  _thread->quit();
  _thread->wait();
  _recorderThread =nullptr;
}

/**
* @brief Запускаем запись
* @return
*/
bool Recorder::startRec()
{
  _recordingRequested =true;
  if ( _starting || _recorderThread->isRecording() ) { return true; }
  _retryTimer->stop();
  _starting =true;
  const bool started =tryStartRec();
  _starting =false;
  if ( !started ) {
    stopRecording();
    if ( _recordingRequested ) { _retryTimer->start(); }
  }
  return started;
}

bool Recorder::tryStartRec()
{
  if ( !_camera->go() ) { return false; }
  _cameraAcquired =true;
  if ( !_recordingRequested ) { return false; } //-- Остановка могла прийти во время подключения
  auto streamer =dynamic_cast<NS_RSTP::IQRTSPStream*>(_camera->getStreamer());
  if ( streamer==nullptr ) { return false; }
  const QList<QByteArray> parameters =sdpCodecParameterSets(_camera->getSDPMedia());
  if ( !QMetaObject::invokeMethod(_recorderThread, [this, streamer, parameters](){
    _recorderThread->setSource(streamer, parameters);
  }, Qt::BlockingQueuedConnection) ) { return false; }
  if ( checkNeedNewFile() ) { if ( !makeNewRecFile() ) { return false; } }
  else if ( !setRecorderThreadNewRecFileInfo(_curFileInfo) ) { return false; }

  QMetaObject::invokeMethod(_recorderThread, &RecorderThread::onStarted, Qt::BlockingQueuedConnection);
  if ( !_recorderThread->isRecording() ) { return false; }
  _makeNewRecFileIfNeedTimer->start();
  return true;
}

/**
* @brief Останавливаем запись
*/
bool Recorder::stopRec()
{
  _recordingRequested =false;
  _retryTimer->stop();
  stopRecording();
  return true;
}

void Recorder::stopRecording()
{
  _makeNewRecFileIfNeedTimer->stop();
  QMetaObject::invokeMethod(_recorderThread, &RecorderThread::onStopped, Qt::BlockingQueuedConnection);
  if ( _curFileInfo!=nullptr ) { _curFileInfo->size =currentFileSize(); saveFilesList(); }
  if ( _cameraAcquired ) { _cameraAcquired =false;  _camera->stop(); }
}

/**
* @brief Инициализация всего необходимого
* @return
*/
bool Recorder::init()
{
  if ( !loadFilesList() ) { return false; }
  return true;
}

/**
* @brief Отдаём наш идентификатор
* @return
*/
quint32 Recorder::id() const
{
  return _settings.id;
}

/**
* @brief Отадём инфу о всех наших файлах
* @return
*/
QMap<quint64, TRecFileInfo> Recorder::filesInfo() const
{
  TRecFilesList files =_filesList;
  if ( _curFileInfo!=nullptr ) { files[_curFileInfo->id].size =currentFileSize(); }
  return files;
}

/**
* @brief Отдаём инфу о текущем файле
* @return
*/
TRecFileInfo Recorder::fileInfo() const
{
  if ( _curFileInfo==nullptr ) { return TRecFileInfo(); }
  TRecFileInfo info =*_curFileInfo;
  info.size =currentFileSize();
  return info;
}

/**
* @brief При ошибке камеры
*/
void Recorder::onCameraError()
{
  if ( !_recordingRequested ) { return; }
  stopRecording();
  if ( !_starting ) { _retryTimer->start(); }
}

/**
* @brief При ошибке потока самописца
*/
void Recorder::onRecorderThreadError()
{
  onCameraError();
}

/**
 * @brief Задаём самописцу новую информацию о файле, в который писать
 * @param recFileInfo
 */
bool Recorder::setRecorderThreadNewRecFileInfo(TRecFileInfo *recFileInfo)
{
  const TRecFileInfo next =*recFileInfo;
  TRecFileInfo previous;
  bool opened =false;
  QMetaObject::invokeMethod(_recorderThread, [this, &previous, &opened, next](){
    previous =_recorderThread->fileInfo();
    opened =_recorderThread->setRecFileInfo(next);
  }, Qt::BlockingQueuedConnection);
  if ( !previous.path.isEmpty() && previous.id!=next.id && _filesList.contains(previous.id) ) {
    _filesList[previous.id].size =previous.size;
  }
  return opened;
}

size_t Recorder::currentFileSize() const
{
  return _curFileInfo? _recorderThread->fileSize(_curFileInfo->id, _curFileInfo->size) : 0;
}

/**
* @brief Проверяем, нужен ли новый файл для записи
* @return
*/
bool Recorder::checkNeedNewFile() const
{
  //-- Если вообще нет активного файла записи
  if ( _curFileInfo==nullptr ) { return true; }
  //-- Если размер уже превышает максимальный
  if ( _settings.maxFileSize>0 && currentFileSize()>=_settings.maxFileSize ) { return true; }
  //-- Если файл создан до времени после которого нужно создать новый файл
  QDateTime newFileAt =QDateTime(QDate::currentDate(), _settings.newFileAtTime.addSecs(-1)); //-- -1 что бы при времени 0:0:0 был ещё пошлый день
  if ( _settings.newFileAtTime.isValid() && _curFileInfo->dt<newFileAt && newFileAt<QDateTime::currentDateTime() ) { return true; }
  return false;
}

/**
* @brief Устанавливаем новый файл для записи самописцу
*/
bool Recorder::makeNewRecFile()
{
  qDebug()<<"";

  uint64_t newFileId;
  //-- Если есть ограничение на максимальное количество файлов - перезапись по кругу
  if ( _settings.maxFilesCount>0 ) {
    //-- По кругу перебираем номера, даже если некоторые файлы были удалены
    newFileId =_curFileInfo? (_curFileInfo->id+1)%_settings.maxFilesCount : 0;
  } else { //-- Новый
    newFileId =_filesList.isEmpty()? 0 : _filesList.lastKey()+1;
  }

  if ( !_filesList.contains(newFileId) ) { //-- Создаём новый файл, если выбранный номер отсутствует в списке
    QString fileName =_settings.fileNameFormat;
    fileName.replace("{recorderId}", QString::number(_settings.id));
    fileName.replace("{cameraId}", QString::number(_settings.camID));
    fileName.replace("{fileId}", QString::number(newFileId));
    fileName.replace("{date}", QDateTime::currentDateTime().toString("yyyy-MM-dd_HH-mm-ss"));
    QString filePath =QString("%1/%2").arg(_settings.savePath, fileName);
    _filesList[newFileId] =TRecFileInfo{.id =newFileId, .path =filePath};
  }
  _curFileInfo =&_filesList[newFileId];
  _curFileInfo->size =0; //-- Что бы начал заново несмотря на текущий размер файла в системе
  _curFileInfo->dt =QDateTime::currentDateTime();
  if ( !setRecorderThreadNewRecFileInfo(_curFileInfo) ) { return false; }
  return saveFilesList();
}

/**
* @brief Устанавливаем новый файл для записи самописцу, если он нужен
* @return true если не нужен или нужен и задали успешно. При ошибке будет сигнал.
*/
bool Recorder::makeNewRecFileIfNeed()
{
  //-- Не нужен новый
  if ( !checkNeedNewFile() ) {
    //-- Если не нужен новый, то хотя бы периодически обновим информацию о текущем
    saveFilesList();
    return true;
  }
  //-- Нужен новый
  saveFilesList(); //-- Сохраним финальную инфу о текущем файле
  return makeNewRecFile();
}

/**
* @brief Прогрузим список записанных нами файлов
* @return
*/
bool Recorder::loadFilesList()
{
  _filesListFile.setFileName(QString("%1/Recorder%2_%3.xml").arg(_settings.savePath).arg(_settings.id).arg("rec")); //TODO: В настройки формат пути

  if ( !_filesListFile.open(QIODevice::ReadWrite | QIODevice::Text) ) {
    qWarning()<< "Unable open records info file"<<_filesListFile.fileName()<<"!";
    return false;
  }

  _filesListFile.reset();
  _filesList.clear();

  int curID =-1;

  QXmlStreamReader xml(&_filesListFile);
  while ( !xml.atEnd()  ) {
    if ( xml.hasError() ) { qWarning()<<"Records info file has error syntax"<<xml.name(); return false; }
    QXmlStreamReader::TokenType token =xml.readNext();
    if ( (token==QXmlStreamReader::StartDocument) || (token==QXmlStreamReader::EndDocument) ) { continue; }
    if ( token==QXmlStreamReader::StartElement ) {
      if ( xml.name()=="file" )  {
        TRecFileInfo rf;
        rf.path =xml.attributes().value("path").toString();
        rf.size =xml.attributes().value("size").toULongLong();
        rf.id =xml.attributes().value("fileID").toUInt();
        rf.dt =QDateTime::fromString(xml.attributes().value("created").toString(), "dd.MM.yyyy hh:mm:ss");
        //-- Если файла фактически не существует уже, то пропускаем
        if ( !QFile::exists(rf.path) ) { qWarning()<<"Record file with patn"<<rf.path<<"not exists - skipped"; continue; }
        _filesList[rf.id] =rf;
      } else
      if ( xml.name()=="cur" ) {
        curID =xml.attributes().value("fileID").toUInt();
      }
    }
  }

  if ( curID>=0 && _filesList.contains(curID) ) {
    _curFileInfo =&_filesList[curID];
  }

  return true;
}

/**
* @brief Сохраним список записанных нами файлов
* @return
*/
bool Recorder::saveFilesList()
{
  if ( !_filesListFile.isOpen() ) { return false; }
  if ( _curFileInfo!=nullptr ) { _curFileInfo->size =currentFileSize(); }
  _filesListFile.resize(0);

  //-- Записываем всё из _files
  QXmlStreamWriter xml(&_filesListFile);
  xml.writeStartElement("files");
  foreach (TRecFileInfo rf, _filesList) {
    xml.writeStartElement("file");
      xml.writeAttribute("ripperID", QString::number(_settings.id));
      xml.writeAttribute("path", rf.path);
      xml.writeAttribute("size", QString::number(rf.size));
      xml.writeAttribute("created", rf.dt.toString("dd.MM.yyyy hh:mm:ss"));
      xml.writeAttribute("fileID", QString::number(rf.id));
    xml.writeEndElement();
  }

  if ( _curFileInfo!=nullptr ) {
    xml.writeStartElement("cur");
      xml.writeAttribute("fileID", QString::number(_curFileInfo->id));
    xml.writeEndElement();
  }
  xml.writeEndElement();

  _filesListFile.flush();

  return true;
}
