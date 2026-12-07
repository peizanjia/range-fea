#ifndef NEW_MODEL_DIALOG_H
#define NEW_MODEL_DIALOG_H

#include <QDialog>
#include <QLineEdit>

class QComboBox;

class NewModelDialog : public QDialog
{
    Q_OBJECT

    protected:

        //! Name editor.
        QLineEdit *editName;
        //! Description editor.
        QLineEdit *editDesc;
        QComboBox *space;

    public:

        //! Constructor.
        explicit NewModelDialog(QWidget *parent = nullptr);

        //! Execute dialog.
        int exec();
        
};

#endif /* NEW_MODEL_DIALOG_H */
